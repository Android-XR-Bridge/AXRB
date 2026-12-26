package android.widget;

import android.content.Context;
import android.view.ViewConfiguration;
import android.view.animation.AnimationUtils;
import android.view.animation.Interpolator;

/**
 * Says where a scrolled content is at the moment, on its way to a target or
 * after a fling. It moves nothing itself: the view asks in every frame.
 */
public class Scroller {
    private static final int DEFAULT_DURATION = 250;

    private final Interpolator mInterpolator;
    private final boolean mFlywheel;
    private final ScrollCurves mCurves;
    private final float mGravity;
    private float mSlowing;  // only for getCurrVelocity() on the way to a target

    private boolean mFling;
    private boolean mFinished = true;
    private long mStartTime;
    private int mDuration;
    private float mPerMillisecond;
    private int mStartX;
    private int mStartY;
    private int mCurrX;
    private int mCurrY;
    private int mFinalX;
    private int mFinalY;
    private float mDeltaX;
    private float mDeltaY;
    private int mMinX;
    private int mMaxX;
    private int mMinY;
    private int mMaxY;
    private int mDistance;
    private float mVelocity;
    private float mCurrVelocity;

    public Scroller(Context context) {
        this(context, null);
    }

    public Scroller(Context context, Interpolator interpolator) {
        this(context, interpolator, context.getApplicationInfo().targetSdkVersion >= 11);
    }

    /** With flywheel, a fling in the direction of one that still goes on adds to its speed. */
    public Scroller(Context context, Interpolator interpolator, boolean flywheel) {
        mInterpolator = interpolator == null ? ScrollCurves.VISCOUS : interpolator;
        mFlywheel = flywheel;
        mCurves = new ScrollCurves(context);
        mGravity = ScrollCurves.gravity(context);
        mSlowing = mGravity * ViewConfiguration.getScrollFriction();
    }

    public final void setFriction(float friction) {
        mSlowing = mGravity * friction;
        mCurves.setFriction(friction);
    }

    public final boolean isFinished() {
        return mFinished;
    }

    public final void forceFinished(boolean finished) {
        mFinished = finished;
    }

    public final int getDuration() {
        return mDuration;
    }

    public final int getCurrX() {
        return mCurrX;
    }

    public final int getCurrY() {
        return mCurrY;
    }

    public float getCurrVelocity() {
        return mFling ? mCurrVelocity : mVelocity - mSlowing * timePassed() / 2000;
    }

    public final int getStartX() {
        return mStartX;
    }

    public final int getStartY() {
        return mStartY;
    }

    public final int getFinalX() {
        return mFinalX;
    }

    public final int getFinalY() {
        return mFinalY;
    }

    /** Moves on to the present time. False once the end was reached and told. */
    public boolean computeScrollOffset() {
        if (mFinished) return false;
        final int passed = timePassed();
        if (passed >= mDuration) {
            abortAnimation();
        } else if (mFling) {
            final float t = (float) passed / mDuration, way = ScrollCurves.flingWay(t);
            mCurrVelocity = ScrollCurves.flingSpeed(t) * mDistance / mDuration * 1000;
            mCurrX = within(mStartX + Math.round(way * (mFinalX - mStartX)), mMinX, mMaxX);
            mCurrY = within(mStartY + Math.round(way * (mFinalY - mStartY)), mMinY, mMaxY);
            mFinished = mCurrX == mFinalX && mCurrY == mFinalY;
        } else {
            final float way = mInterpolator.getInterpolation(passed * mPerMillisecond);
            mCurrX = mStartX + Math.round(way * mDeltaX);
            mCurrY = mStartY + Math.round(way * mDeltaY);
        }
        return true;
    }

    private static int within(int value, int min, int max) {
        return Math.max(Math.min(value, max), min);
    }

    private void start(boolean fling, int startX, int startY, int duration) {
        mFling = fling;
        mFinished = false;
        mStartX = startX;
        mStartY = startY;
        mStartTime = AnimationUtils.currentAnimationTimeMillis();
        mDuration = duration;
    }

    public void startScroll(int startX, int startY, int dx, int dy) {
        startScroll(startX, startY, dx, dy, DEFAULT_DURATION);
    }

    public void startScroll(int startX, int startY, int dx, int dy, int duration) {
        start(false, startX, startY, duration);
        mPerMillisecond = 1f / duration;
        mFinalX = startX + dx;
        mFinalY = startY + dy;
        mDeltaX = dx;
        mDeltaY = dy;
    }

    public void fling(int startX, int startY, int velocityX, int velocityY, int minX, int maxX, int minY, int maxY) {
        if (mFlywheel && !mFinished) {
            final float dx = mFinalX - mStartX, dy = mFinalY - mStartY, way = (float) Math.hypot(dx, dy), speed = getCurrVelocity();
            final float oldX = dx / way * speed, oldY = dy / way * speed;
            if (Math.signum(velocityX) == Math.signum(oldX) && Math.signum(velocityY) == Math.signum(oldY)) {
                velocityX += oldX;
                velocityY += oldY;
            }
        }
        mVelocity = (float) Math.hypot(velocityX, velocityY);
        start(true, startX, startY, mCurves.flingDuration(mVelocity));
        final double distance = mCurves.flingDistance(mVelocity);
        mDistance = (int) (distance * Math.signum(mVelocity));
        mMinX = minX;
        mMaxX = maxX;
        mMinY = minY;
        mMaxY = maxY;
        mFinalX = within(startX + (int) Math.round(distance * (mVelocity == 0 ? 1 : velocityX / mVelocity)), minX, maxX);
        mFinalY = within(startY + (int) Math.round(distance * (mVelocity == 0 ? 1 : velocityY / mVelocity)), minY, maxY);
    }

    /** At once to the end. */
    public void abortAnimation() {
        mCurrX = mFinalX;
        mCurrY = mFinalY;
        mFinished = true;
    }

    /** Ends that many milliseconds from now. */
    public void extendDuration(int extend) {
        mDuration = timePassed() + extend;
        mPerMillisecond = 1f / mDuration;
        mFinished = false;
    }

    public int timePassed() {
        return (int) (AnimationUtils.currentAnimationTimeMillis() - mStartTime);
    }

    public void setFinalX(int newX) {
        mFinalX = newX;
        mDeltaX = mFinalX - mStartX;
        mFinished = false;
    }

    public void setFinalY(int newY) {
        mFinalY = newY;
        mDeltaY = mFinalY - mStartY;
        mFinished = false;
    }

    /** @hide */
    public boolean isScrollingInDirection(float xvel, float yvel) {
        return !mFinished && Math.signum(xvel) == Math.signum(mFinalX - mStartX)
                && Math.signum(yvel) == Math.signum(mFinalY - mStartY);
    }
}
