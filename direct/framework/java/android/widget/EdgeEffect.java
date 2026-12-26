package android.widget;

import android.animation.ValueAnimator;
import android.content.Context;
import android.content.res.TypedArray;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.util.AttributeSet;
import android.view.animation.AnimationUtils;

/**
 * Shows that a list is pulled over its end, or that a fling ran into it.
 *
 * How far it is pulled and how it springs back is as on Android 12 and later,
 * where the whole content stretches by that distance. Here a glow at the edge
 * shows it, as on earlier versions.
 */
public class EdgeEffect {
    private static final int IDLE = 0;
    private static final int PULLED = 1;
    private static final int RECEDING = 2;

    // The spring that pulls the content back: its frequency in rad/s, a little less than critically damped.
    private static final double FREQUENCY = 24.657;
    private static final double DAMPING = 0.98;
    private static final float SPEED_OF_FLING = 13;  // what a fling gives to the spring, in parts of its own speed
    private static final float LAST_SPEED = 200;     // px/s, constant over the last LAST_WAY pixels
    private static final float LAST_WAY = 8;

    /** The glow is the lowest part of a large circle: how wide and how high, for a width of 1. */
    private static final float RADIUS = 1.2f;
    private static final float ARC = RADIUS * (1 - (float) Math.cos(Math.PI / 6));
    private static final float MAX_ALPHA = 0.15f;

    private final Paint mPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private int mColor;
    private float mWidth;
    private float mHeight;

    private int mState = IDLE;
    private float mPulled;    // may be negative after a pull the other way
    private float mDistance;  // 0 to 1, parts of the height
    private float mSpeed;     // px/s
    private long mTime;
    private float mPlace = 0.5f;  // where along the edge, 0 to 1
    private float mTargetPlace = 0.5f;

    public EdgeEffect(Context context) {
        this(context, null);
    }

    public EdgeEffect(Context context, AttributeSet attrs) {
        final TypedArray a = context.obtainStyledAttributes(attrs, new int[] {android.R.attr.colorEdgeEffect});
        mColor = a.getColor(0, 0xff666666) & 0xffffff | 0x33000000;
        a.recycle();
    }

    public void setSize(int width, int height) {
        mWidth = width;
        mHeight = height;
    }

    /** Whether there is nothing to draw any more. */
    public boolean isFinished() {
        return mState == IDLE;
    }

    public void finish() {
        mState = IDLE;
        mDistance = 0;
        mSpeed = 0;
    }

    public void onPull(float deltaDistance) {
        onPull(deltaDistance, 0.5f);
    }

    /** The finger moved on by a part of the height, at a place along the edge. */
    public void onPull(float deltaDistance, float displacement) {
        if (!ValueAnimator.areAnimatorsEnabled()) {
            finish();
            return;
        }
        if (mState != PULLED) mPulled = mDistance;
        mTargetPlace = displacement;
        mPulled = Math.min(1, mPulled + deltaDistance);
        mDistance = Math.max(0, mPulled);
        mSpeed = 0;
        mState = mDistance == 0 ? IDLE : PULLED;
    }

    /** Like onPull, but never pulls the other way. Returns how much of the movement it took. */
    public float onPullDistance(float deltaDistance, float displacement) {
        if (!ValueAnimator.areAnimatorsEnabled()) return 0;
        final float delta = Math.max(0, deltaDistance + mDistance) - mDistance;
        if (delta == 0 && mDistance == 0) return 0;
        onPull(delta, displacement);
        return delta;
    }

    /** What has to be pulled back until nothing is shown. */
    public float getDistance() {
        return mDistance;
    }

    public void onRelease() {
        mPulled = 0;
        if (mState == PULLED) recede(0);
    }

    /** A fling reached the edge with this speed. */
    public void onAbsorb(int velocity) {
        if (ValueAnimator.areAnimatorsEnabled()) recede(velocity * SPEED_OF_FLING);
        else finish();
    }

    private void recede(float speed) {
        mState = RECEDING;
        mSpeed = speed;
        mTime = AnimationUtils.currentAnimationTimeMillis();
    }

    public void setColor(int color) {
        mColor = color;
    }

    public int getColor() {
        return mColor;
    }

    /** At the top edge of the canvas. Returns whether it goes on and has to be drawn again. */
    public boolean draw(Canvas canvas) {
        if (!ValueAnimator.areAnimatorsEnabled()) finish();
        if (mState == RECEDING) spring();
        mPlace = (mPlace + mTargetPlace) / 2;
        if (mDistance > 0) glow(canvas);
        final boolean more = mState != IDLE;
        if (mState == RECEDING && mDistance == 0 && mSpeed == 0) mState = IDLE;
        return more;
    }

    private void glow(Canvas canvas) {
        final float radius = mWidth * RADIUS;
        final int height = (int) Math.min(mHeight, mWidth * ARC);
        final float shown = (float) (1 - 1 / Math.sqrt(mDistance * height) - 0.3) / 0.7f;
        if (height <= 0 || !(shown > 0)) return;
        final int before = canvas.save();
        canvas.scale(1, shown * Math.min(1, mHeight / mWidth), mWidth / 2, 0);
        canvas.clipRect(0, 0, mWidth, height);
        mPaint.setColor(mColor);
        mPaint.setAlpha((int) (255 * Math.min(MAX_ALPHA, mDistance * 0.8f)));
        canvas.drawCircle(mWidth / 2 + mWidth * (Math.max(0, Math.min(mPlace, 1)) - 0.5f) / 2, height - radius, radius, mPaint);
        canvas.restoreToCount(before);
    }

    public int getMaxHeight() {
        return (int) mHeight;
    }

    /** Moves the spring on to the present time. */
    private void spring() {
        final long now = AnimationUtils.currentAnimationTimeMillis();
        final float seconds = (now - mTime) / 1000f;
        if (now <= mTime) return;
        mTime = now;
        if (!(mHeight > 0)) {  // never told a size: nothing to show
            stand();
            return;
        }
        final float way = mDistance * mHeight;
        if (Math.abs(mSpeed) <= LAST_SPEED && Math.abs(way) < LAST_WAY && Math.signum(mSpeed) == -Math.signum(mDistance)) {
            mSpeed = -LAST_SPEED;
            mDistance += mSpeed * seconds / mHeight;
            if (mDistance <= 0) stand();
            return;
        }
        final double frequency = FREQUENCY * Math.sqrt(1 - DAMPING * DAMPING), fading = DAMPING * FREQUENCY;
        final double swing = (fading * way + mSpeed) / frequency;
        final double left = Math.exp(-fading * seconds), cos = Math.cos(frequency * seconds), sin = Math.sin(frequency * seconds);
        final double distance = left * (way * cos + swing * sin);
        mSpeed = (float) (-fading * distance + left * frequency * (swing * cos - way * sin));
        mDistance = (float) distance / mHeight;
        if (mDistance > 1) {
            mDistance = 1;
            mSpeed = 0;
        }
        if (distance < 0 || Math.abs(mSpeed) < 0.01 && distance < 0.001) stand();
    }

    private void stand() {
        mDistance = 0;
        mSpeed = 0;
    }
}
