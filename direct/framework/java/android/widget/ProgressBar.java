package android.widget;

import android.content.Context;
import android.content.res.TypedArray;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.SystemClock;
import android.util.AttributeSet;
import android.view.View;

/**
 * Widget.Material.ProgressBar: a turning arc, or with the horizontal style a
 * bar that fills up (or runs along while indeterminate).
 */
public class ProgressBar extends View {
    private static final int TURN_MILLIS = 1333;

    private int mMin;
    private int mMax = 100;
    private int mProgress;
    private int mSecondaryProgress;
    private boolean mIndeterminate;
    private boolean mOnlyIndeterminate;
    private final Paint mPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final int mColor = TextView.themeColor(getContext(), android.R.attr.colorAccent, 0xFF009688);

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
        setMinimumWidth(a.getDimensionPixelSize(android.R.styleable.ProgressBar_minWidth, 0));
        setMinimumHeight(a.getDimensionPixelSize(android.R.styleable.ProgressBar_minHeight, 0));
        mMin = a.getInt(android.R.styleable.ProgressBar_min, mMin);
        setMax(a.getInt(android.R.styleable.ProgressBar_max, mMax));
        setProgress(a.getInt(android.R.styleable.ProgressBar_progress, mProgress));
        a.recycle();
    }

    public synchronized void setIndeterminate(boolean indeterminate) {
        mIndeterminate = indeterminate || mOnlyIndeterminate;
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
        setMeasuredDimension(
                resolveSize(getSuggestedMinimumWidth() + getPaddingLeft() + getPaddingRight(), widthMeasureSpec),
                resolveSize(getSuggestedMinimumHeight() + getPaddingTop() + getPaddingBottom(), heightMeasureSpec));
    }

    private float along(int progress) {
        return mMax > mMin ? (float) (progress - mMin) / (mMax - mMin) : 0;
    }

    @Override
    protected synchronized void onDraw(Canvas canvas) {
        super.onDraw(canvas);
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
}
