package android.widget;

import android.content.Context;
import android.content.res.TypedArray;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.drawable.Animatable;
import android.graphics.drawable.AnimationDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.LayerDrawable;
import android.graphics.drawable.RotateDrawable;
import android.os.SystemClock;
import android.util.AttributeSet;
import android.view.View;

/**
 * Widget.Material.ProgressBar: a turning arc, or with the horizontal style a
 * bar that fills up (or runs along while indeterminate). It paints them itself
 * until the app sets a drawable or asks for the one of the style.
 */
public class ProgressBar extends View {
    private static final int TURN_MILLIS = 1333;
    private static final int MAX_LEVEL = 10000;

    private int mMin;
    private int mMax = 100;
    private int mProgress;
    private int mSecondaryProgress;
    private boolean mIndeterminate;
    private boolean mOnlyIndeterminate;
    private final Paint mPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final int mColor = TextView.themeColor(getContext(), android.R.attr.colorAccent, 0xFF009688);

    private Drawable mIndeterminateDrawable, mProgressDrawable;
    /** 0: the drawable counts. Otherwise the bar paints itself: the id of the framework's drawable, or -1 if the style has none. */
    private int mIndeterminateId = -1, mProgressId = -1;
    private int mMaxWidth = 48, mMaxHeight = 48;
    private int mDuration = 4000;
    private boolean mSeen, mStart, mInDrawing;
    private final long mThread = Thread.currentThread().getId();

    public ProgressBar(Context context) {
        this(context, null);
    }

    public ProgressBar(Context context, AttributeSet attrs) {
        this(context, attrs, android.R.attr.progressBarStyle);
    }

    public ProgressBar(Context context, AttributeSet attrs, int defStyleAttr) {
        this(context, attrs, defStyleAttr, 0);
    }

    public ProgressBar(Context context, AttributeSet attrs, int defStyleAttr, int defStyleRes) {
        super(context, attrs, defStyleAttr, defStyleRes);
        final TypedArray a = context.obtainStyledAttributes(attrs, android.R.styleable.ProgressBar, defStyleAttr,
                defStyleRes);
        mOnlyIndeterminate = a.getBoolean(android.R.styleable.ProgressBar_indeterminateOnly, false);
        mIndeterminate = mOnlyIndeterminate || a.getBoolean(android.R.styleable.ProgressBar_indeterminate, false);
        Drawable own = appDrawable(a, android.R.styleable.ProgressBar_progressDrawable);
        if (own != null) setProgressDrawable(own);
        else mProgressId = a.getResourceId(android.R.styleable.ProgressBar_progressDrawable, -1);
        mMaxWidth = a.getDimensionPixelSize(android.R.styleable.ProgressBar_maxWidth, mMaxWidth);
        mMaxHeight = a.getDimensionPixelSize(android.R.styleable.ProgressBar_maxHeight, mMaxHeight);
        mDuration = Math.max(1, a.getInt(android.R.styleable.ProgressBar_indeterminateDuration, mDuration));
        setMinimumWidth(a.getDimensionPixelSize(android.R.styleable.ProgressBar_minWidth, 0));
        setMinimumHeight(a.getDimensionPixelSize(android.R.styleable.ProgressBar_minHeight, 0));
        mMin = a.getInt(android.R.styleable.ProgressBar_min, mMin);
        setMax(a.getInt(android.R.styleable.ProgressBar_max, mMax));
        setProgress(a.getInt(android.R.styleable.ProgressBar_progress, mProgress));
        own = appDrawable(a, android.R.styleable.ProgressBar_indeterminateDrawable);
        if (own != null) setIndeterminateDrawable(own);
        else mIndeterminateId = a.getResourceId(android.R.styleable.ProgressBar_indeterminateDrawable, -1);
        a.recycle();
    }

    /** A drawable of the layout or style, or null if it is the framework's. */
    private static Drawable appDrawable(TypedArray a, int index) {
        return a.getResourceId(index, 0) >>> 24 == 1 ? null : a.getDrawable(index);
    }

    public void setIndeterminateDrawable(Drawable d) {
        if (mIndeterminateId == 0 && d == mIndeterminateDrawable) return;
        mIndeterminateId = 0;
        use(d, mProgressDrawable);
    }

    public Drawable getIndeterminateDrawable() {
        if (mIndeterminateId > 0) {
            use(getContext().getDrawable(mIndeterminateId), mProgressDrawable);
            mIndeterminateId = 0;
        }
        return mIndeterminateDrawable;
    }

    public void setProgressDrawable(Drawable d) {
        if (mProgressId == 0 && d == mProgressDrawable) return;
        mProgressId = 0;
        use(mIndeterminateDrawable, d);
        if (d != null && d.getMinimumHeight() > mMaxHeight) {
            mMaxHeight = d.getMinimumHeight();
            requestLayout();
        }
    }

    public Drawable getProgressDrawable() {
        if (mProgressId > 0) {
            use(mIndeterminateDrawable, getContext().getDrawable(mProgressId));
            mProgressId = 0;
        }
        return mProgressDrawable;
    }

    public Drawable getCurrentDrawable() {
        return mIndeterminate ? getIndeterminateDrawable() : getProgressDrawable();
    }

    private void use(Drawable indeterminate, Drawable progress) {
        for (Drawable d : new Drawable[] {mIndeterminateDrawable, mProgressDrawable}) {
            if (d == null || d == indeterminate || d == progress) continue;
            if (d instanceof Animatable) ((Animatable) d).stop();
            d.setVisible(false, false);
            d.setCallback(null);
        }
        mIndeterminateDrawable = indeterminate;
        mProgressDrawable = progress;
        if (indeterminate != null) indeterminate.setCallback(this);
        if (progress != null) progress.setCallback(this);
        drawableStateChanged();
        place(getWidth(), getHeight());
        refresh();
        move();
    }

    /** The drawable that is seen moves, the other one rests. */
    private void move() {
        final boolean moves = mSeen && mIndeterminate;
        final Drawable d = mIndeterminateDrawable;
        if (mProgressDrawable != null) mProgressDrawable.setVisible(mSeen && !mIndeterminate, false);
        if (d != null) d.setVisible(moves || mSeen && d == mProgressDrawable, false);
        // A <rotate> turns by its level here, and an <animated-rotate> once it is visible.
        mStart = moves && d instanceof Animatable && !(d instanceof RotateDrawable);
        if (!moves && d instanceof Animatable) ((Animatable) d).stop();
        postInvalidate();
    }

    private void look(boolean window) {
        final boolean seen = window && isShown();
        if (seen == mSeen) return;
        mSeen = seen;
        move();
    }

    @Override
    protected void onWindowVisibilityChanged(int visibility) {
        super.onWindowVisibilityChanged(visibility);
        look(visibility == VISIBLE);
    }

    @Override
    protected void onVisibilityChanged(View changedView, int visibility) {
        super.onVisibilityChanged(changedView, visibility);
        look(getWindowVisibility() == VISIBLE);
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        place(w, h);
    }

    private void place(int w, int h) {
        w -= getPaddingLeft() + getPaddingRight();
        h -= getPaddingTop() + getPaddingBottom();
        final Drawable d = mIndeterminateDrawable;
        if (d != null) {
            int width = w, height = h;
            if (mOnlyIndeterminate && !(d instanceof AnimationDrawable)) { // a turning picture keeps its shape
                final float aspect = (float) d.getIntrinsicWidth() / d.getIntrinsicHeight();
                if ((float) w / h > aspect) width = (int) (h * aspect);
                else height = (int) (w / aspect);
            }
            final int left = (w - width) / 2, top = (h - height) / 2;
            d.setBounds(left, top, left + width, top + height);
        }
        if (mProgressDrawable != null) mProgressDrawable.setBounds(0, 0, w, h);
    }

    /** Shows the progress in the layers of the drawable that are meant for it, or in all of it. */
    private void refresh() {
        final Drawable d = mProgressDrawable;
        if (d == null) return;
        if (Thread.currentThread().getId() != mThread) {
            post(this::refresh);
            return;
        }
        final LayerDrawable layers = d instanceof LayerDrawable ? (LayerDrawable) d : null;
        final Drawable second = layers != null ? layers.findDrawableByLayerId(android.R.id.secondaryProgress) : null;
        final Drawable first = layers != null ? layers.findDrawableByLayerId(android.R.id.progress) : null;
        if (second != null) second.setLevel((int) (along(mSecondaryProgress) * MAX_LEVEL));
        (first != null ? first : d).setLevel((int) (along(mProgress) * MAX_LEVEL));
    }

    @Override
    protected boolean verifyDrawable(Drawable who) {
        return who != null && (who == mIndeterminateDrawable || who == mProgressDrawable) || super.verifyDrawable(who);
    }

    @Override
    public void invalidateDrawable(Drawable who) {
        // Not this.invalidate(): progress bars of apps invalidate their drawable there.
        if (!mInDrawing && verifyDrawable(who)) super.invalidate();
    }

    @Override
    protected void drawableStateChanged() {
        super.drawableStateChanged();
        if (mIndeterminateDrawable != null) mIndeterminateDrawable.setState(getDrawableState());
        if (mProgressDrawable != null) mProgressDrawable.setState(getDrawableState());
    }

    public synchronized void setIndeterminate(boolean indeterminate) {
        final boolean old = mIndeterminate;
        mIndeterminate = indeterminate || mOnlyIndeterminate;
        if (mIndeterminate != old) move();
        postInvalidate();
    }

    public synchronized boolean isIndeterminate() {
        return mIndeterminate;
    }

    public synchronized void setMin(int min) {
        mMin = min;
        setProgress(mProgress);
    }

    public synchronized int getMin() {
        return mMin;
    }

    public synchronized void setMax(int max) {
        mMax = Math.max(max, mMin);
        setProgress(mProgress);
    }

    public synchronized int getMax() {
        return mMax;
    }

    public synchronized void setProgress(int progress) {
        mProgress = Math.max(mMin, Math.min(progress, mMax));
        refresh();
        postInvalidate();
    }

    public void setProgress(int progress, boolean animate) {
        setProgress(progress);
    }

    public synchronized int getProgress() {
        return mIndeterminate ? 0 : mProgress;
    }

    public synchronized void setSecondaryProgress(int progress) {
        mSecondaryProgress = Math.max(mMin, Math.min(progress, mMax));
        refresh();
        postInvalidate();
    }

    public synchronized int getSecondaryProgress() {
        return mSecondaryProgress;
    }

    public final synchronized void incrementProgressBy(int diff) {
        setProgress(mProgress + diff);
    }

    @Override
    protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
        int width = getSuggestedMinimumWidth(), height = getSuggestedMinimumHeight();
        final Drawable d = mIndeterminate ? mIndeterminateDrawable : mProgressDrawable;
        if (d != null) {
            width = Math.max(width, Math.min(mMaxWidth, d.getIntrinsicWidth()));
            height = Math.max(height, Math.min(mMaxHeight, d.getIntrinsicHeight()));
        }
        setMeasuredDimension(resolveSize(width + getPaddingLeft() + getPaddingRight(), widthMeasureSpec),
                resolveSize(height + getPaddingTop() + getPaddingBottom(), heightMeasureSpec));
    }

    private float along(int progress) {
        return mMax > mMin ? (float) (progress - mMin) / (mMax - mMin) : 0;
    }

    @Override
    protected synchronized void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if ((mIndeterminate ? mIndeterminateId : mProgressId) == 0) {
            drawDrawable(canvas, mIndeterminate ? mIndeterminateDrawable : mProgressDrawable);
            return;
        }
        final float d = getResources().getDisplayMetrics().density;
        final float left = getPaddingLeft(), top = getPaddingTop();
        final float width = getWidth() - getPaddingRight() - left, height = getHeight() - getPaddingBottom() - top;
        final float turn = SystemClock.uptimeMillis() % TURN_MILLIS / (float) TURN_MILLIS;
        mPaint.setColor(mColor);
        if (mOnlyIndeterminate) {
            final float size = Math.min(width, height) * 0.8f, stroke = Math.max(2 * d, size / 10);
            final float x = left + (width - size) / 2, y = top + (height - size) / 2;
            mPaint.setStyle(Paint.Style.STROKE);
            mPaint.setStrokeWidth(stroke);
            final float sweep = 30 + 240 * (float) Math.abs(Math.sin(Math.PI * turn));
            canvas.drawArc(x + stroke / 2, y + stroke / 2, x + size - stroke / 2, y + size - stroke / 2, 360 * turn - 90,
                    sweep, false, mPaint);
        } else {
            mPaint.setStyle(Paint.Style.FILL);
            final float y = top + height / 2 - 2 * d, bottom = y + 4 * d;
            mPaint.setAlpha(0x42);
            canvas.drawRect(left, y, left + width, bottom, mPaint);
            if (mIndeterminate) {
                mPaint.setAlpha(255);
                final float from = turn * 1.4f - 0.4f;
                canvas.drawRect(left + width * Math.max(0, from), y, left + width * Math.min(1, from + 0.4f), bottom, mPaint);
            } else {
                canvas.drawRect(left, y, left + width * along(mSecondaryProgress), bottom, mPaint);
                mPaint.setAlpha(255);
                canvas.drawRect(left, y, left + width * along(mProgress), bottom, mPaint);
            }
        }
        if (mIndeterminate) postInvalidateOnAnimation();
    }

    private void drawDrawable(Canvas canvas, Drawable d) {
        if (d == null) return;
        if (mIndeterminate && (!(d instanceof Animatable) || d instanceof RotateDrawable)) {
            mInDrawing = true;
            d.setLevel((int) (SystemClock.uptimeMillis() % mDuration * MAX_LEVEL / mDuration));
            mInDrawing = false;
            postInvalidateOnAnimation();
        }
        final int saved = canvas.save();
        canvas.translate(getPaddingLeft(), getPaddingTop());
        d.draw(canvas);
        canvas.restoreToCount(saved);
        if (mStart) {
            mStart = false;
            ((Animatable) d).start();
        }
    }
}
