package android.widget;

import android.content.Context;
import android.content.res.ColorStateList;
import android.content.res.TypedArray;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Matrix;
import android.graphics.PorterDuff;
import android.graphics.drawable.BitmapDrawable;
import android.graphics.drawable.Drawable;
import android.util.AttributeSet;
import android.view.View;

/** Shows a drawable, scaled as its ScaleType says. */
public class ImageView extends View {
    public enum ScaleType {
        MATRIX, FIT_XY, FIT_START, FIT_CENTER, FIT_END, CENTER, CENTER_CROP, CENTER_INSIDE
    }

    private Drawable mDrawable;
    // Set by the constructor through the setters, so without initializers.
    private ScaleType mScaleType;
    private boolean mAdjustViewBounds;
    private int mMaxWidth;
    private int mMaxHeight;
    private int mAlpha;
    private int mLevel;
    private ColorFilter mColorFilter;
    private ColorStateList mTintList;
    private PorterDuff.Mode mTintMode;
    private boolean mHasColorFilter, mHasTint;  // otherwise the drawable keeps its own
    private final Matrix mMatrix = new Matrix();

    public ImageView(Context context) {
        this(context, null);
    }

    public ImageView(Context context, AttributeSet attrs) {
        this(context, attrs, 0);
    }

    public ImageView(Context context, AttributeSet attrs, int defStyleAttr) {
        this(context, attrs, defStyleAttr, 0);
    }

    public ImageView(Context context, AttributeSet attrs, int defStyleAttr, int defStyleRes) {
        super(context, attrs, defStyleAttr, defStyleRes);
        mScaleType = ScaleType.FIT_CENTER;
        mMaxWidth = mMaxHeight = Integer.MAX_VALUE;
        mAlpha = 255;
        readImageAttributes(attrs, defStyleAttr, defStyleRes);
    }

    /** Applies the image attributes the layout or style sets; the rest keep their values. */
    final void readImageAttributes(AttributeSet attrs, int defStyleAttr, int defStyleRes) {
        final TypedArray a = getContext().obtainStyledAttributes(attrs, android.R.styleable.ImageView, defStyleAttr,
                defStyleRes);
        final int type = a.getInt(android.R.styleable.ImageView_scaleType, -1);
        if (type >= 0 && type < ScaleType.values().length) mScaleType = ScaleType.values()[type];
        setAdjustViewBounds(a.getBoolean(android.R.styleable.ImageView_adjustViewBounds, mAdjustViewBounds));
        mMaxWidth = a.getDimensionPixelSize(android.R.styleable.ImageView_maxWidth, mMaxWidth);
        mMaxHeight = a.getDimensionPixelSize(android.R.styleable.ImageView_maxHeight, mMaxHeight);
        final Drawable image = a.getDrawable(android.R.styleable.ImageView_src);
        if (image != null) setImageDrawable(image);
        final ColorStateList tint = a.getColorStateList(android.R.styleable.ImageView_tint);
        if (tint != null) {
            mTintMode = PorterDuff.Mode.SRC_ATOP;  // "for backward compatibility", as AOSP has it
            setImageTintList(tint);
        }
        if (a.hasValue(android.R.styleable.ImageView_tintMode)) {
            setImageTintMode(Drawable.parseTintMode(a.getInt(android.R.styleable.ImageView_tintMode, -1), mTintMode));
        }
        a.recycle();
    }

    public Drawable getDrawable() {
        return mDrawable;
    }

    public void setImageDrawable(Drawable drawable) {
        if (drawable == mDrawable) return;
        final int width = width(mDrawable), height = height(mDrawable);
        if (mDrawable != null) {
            mDrawable.setCallback(null);
            unscheduleDrawable(mDrawable);
        }
        mDrawable = drawable;
        if (drawable != null) {
            drawable.setCallback(this);
            if (drawable.isStateful()) drawable.setState(getDrawableState());
            drawable.setVisible(getVisibility() == VISIBLE, true);
            drawable.setLevel(mLevel);
            if (mAlpha != 255) drawable.setAlpha(mAlpha);
            tint();
            if (mHasColorFilter) drawable.setColorFilter(mColorFilter);
        }
        if (width != width(drawable) || height != height(drawable)) requestLayout();
        invalidate();
    }

    private static int width(Drawable d) {
        return d == null ? -1 : d.getIntrinsicWidth();
    }

    private static int height(Drawable d) {
        return d == null ? -1 : d.getIntrinsicHeight();
    }

    public void setImageResource(int resId) {
        Drawable d = null;
        try {
            if (resId != 0) d = getContext().getDrawable(resId);
        } catch (RuntimeException e) {
            android.util.Log.w("ImageView", "Unable to find resource: " + resId);
        }
        setImageDrawable(d);
    }

    public void setImageBitmap(Bitmap bitmap) {
        setImageDrawable(bitmap == null ? null : new BitmapDrawable(getContext().getResources(), bitmap));
    }

    public void setImageLevel(int level) {
        mLevel = level;
        if (mDrawable != null) mDrawable.setLevel(level);
    }

    public void setImageAlpha(int alpha) {
        mAlpha = alpha & 255;
        if (mDrawable != null) mDrawable.setAlpha(mAlpha);
        invalidate();
    }

    public int getImageAlpha() {
        return mAlpha;
    }

    public void setImageTintList(ColorStateList tint) {
        mTintList = tint;
        mHasTint = true;
        tint();
        invalidate();
    }

    public ColorStateList getImageTintList() {
        return mTintList;
    }

    public void setImageTintMode(PorterDuff.Mode tintMode) {
        mTintMode = tintMode;
        tint();
        invalidate();
    }

    public PorterDuff.Mode getImageTintMode() {
        return mTintMode;
    }

    /** Also for a drawable that comes later. */
    private void tint() {
        if (mDrawable == null) return;
        if (mTintMode != null) mDrawable.setTintMode(mTintMode);
        if (mHasTint) mDrawable.setTintList(mTintList);
    }

    public ColorFilter getColorFilter() {
        return mColorFilter;
    }

    public void setColorFilter(ColorFilter filter) {
        mColorFilter = filter;
        mHasColorFilter = true;
        if (mDrawable != null) mDrawable.setColorFilter(filter);
        invalidate();
    }

    public final void setColorFilter(int color, PorterDuff.Mode mode) {
        setColorFilter(new android.graphics.PorterDuffColorFilter(color, mode));
    }

    public final void setColorFilter(int color) {
        setColorFilter(color, PorterDuff.Mode.SRC_ATOP);
    }

    public final void clearColorFilter() {
        setColorFilter(null);
    }

    public void setScaleType(ScaleType scaleType) {
        if (scaleType == null) throw new NullPointerException();
        if (mScaleType == scaleType) return;
        mScaleType = scaleType;
        requestLayout();
        invalidate();
    }

    public ScaleType getScaleType() {
        return mScaleType;
    }

    /** Used with ScaleType.MATRIX. */
    public void setImageMatrix(Matrix matrix) {
        mMatrix.set(matrix != null ? matrix : new Matrix());
        invalidate();
    }

    public Matrix getImageMatrix() {
        return new Matrix(mScaleType == ScaleType.MATRIX ? mMatrix : placement());
    }

    public void setAdjustViewBounds(boolean adjustViewBounds) {
        mAdjustViewBounds = adjustViewBounds;
        if (adjustViewBounds) mScaleType = ScaleType.FIT_CENTER;
    }

    public boolean getAdjustViewBounds() {
        return mAdjustViewBounds;
    }

    public void setMaxWidth(int maxWidth) {
        mMaxWidth = maxWidth;
        requestLayout();
    }

    public void setMaxHeight(int maxHeight) {
        mMaxHeight = maxHeight;
        requestLayout();
    }

    @Override
    protected boolean verifyDrawable(Drawable who) {
        return who == mDrawable || super.verifyDrawable(who);
    }

    @Override
    protected void drawableStateChanged() {
        super.drawableStateChanged();
        if (mDrawable != null && mDrawable.isStateful() && mDrawable.setState(getDrawableState())) invalidate();
    }

    @Override
    protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
        final int padH = getPaddingLeft() + getPaddingRight(), padV = getPaddingTop() + getPaddingBottom();
        final int imageWidth = Math.max(0, width(mDrawable)), imageHeight = Math.max(0, height(mDrawable));
        int width = resolveSize(Math.max(Math.min(imageWidth, mMaxWidth) + padH, getSuggestedMinimumWidth()),
                widthMeasureSpec);
        int height = resolveSize(Math.max(Math.min(imageHeight, mMaxHeight) + padV, getSuggestedMinimumHeight()),
                heightMeasureSpec);
        if (mAdjustViewBounds && imageWidth > 0 && imageHeight > 0) {
            // The side that is free follows the image's proportions.
            final boolean freeWidth = MeasureSpec.getMode(widthMeasureSpec) != MeasureSpec.EXACTLY;
            final boolean freeHeight = MeasureSpec.getMode(heightMeasureSpec) != MeasureSpec.EXACTLY;
            final float aspect = (float) imageWidth / imageHeight;
            if (freeHeight) {
                height = resolveSize(Math.min((int) ((width - padH) / aspect), mMaxHeight) + padV, heightMeasureSpec);
            }
            if (freeWidth) {
                width = resolveSize(Math.min((int) ((height - padV) * aspect), mMaxWidth) + padH, widthMeasureSpec);
            }
        }
        setMeasuredDimension(width, height);
    }

    /** Where the image goes, relative to the padding box. */
    private Matrix placement() {
        final Matrix m = new Matrix();
        final float boxWidth = getWidth() - getPaddingLeft() - getPaddingRight();
        final float boxHeight = getHeight() - getPaddingTop() - getPaddingBottom();
        final float width = width(mDrawable), height = height(mDrawable);
        if (width <= 0 || height <= 0) return m;
        final float across = boxWidth / width, down = boxHeight / height;
        float scale;
        switch (mScaleType) {
            case CENTER:
                scale = 1;
                break;
            case CENTER_CROP:
                scale = Math.max(across, down);
                break;
            case CENTER_INSIDE:
                scale = Math.min(1, Math.min(across, down));
                break;
            default:
                scale = Math.min(across, down);
                break;
        }
        float at = 0.5f;
        if (mScaleType == ScaleType.FIT_START) at = 0;
        if (mScaleType == ScaleType.FIT_END) at = 1;
        m.setScale(scale, scale);
        m.postTranslate(Math.round((boxWidth - width * scale) * at), Math.round((boxHeight - height * scale) * at));
        return m;
    }

    @Override
    public boolean hasOverlappingRendering() {
        return getBackground() != null && getBackground().getCurrent() != null;
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if (mDrawable == null) return;
        final int right = getWidth() - getPaddingRight(), bottom = getHeight() - getPaddingBottom();
        if (right <= getPaddingLeft() || bottom <= getPaddingTop()) return;
        canvas.save();
        canvas.clipRect(getPaddingLeft(), getPaddingTop(), right, bottom);
        canvas.translate(getPaddingLeft(), getPaddingTop());
        final int width = width(mDrawable), height = height(mDrawable);
        if (width <= 0 || height <= 0 || mScaleType == ScaleType.FIT_XY) {
            mDrawable.setBounds(0, 0, right - getPaddingLeft(), bottom - getPaddingTop());
        } else {
            mDrawable.setBounds(0, 0, width, height);
            canvas.concat(mScaleType == ScaleType.MATRIX ? mMatrix : placement());
        }
        mDrawable.draw(canvas);
        canvas.restore();
    }
}
