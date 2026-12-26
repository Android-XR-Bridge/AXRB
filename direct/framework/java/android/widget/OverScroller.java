package android.widget;

import android.content.Context;
import android.view.animation.AnimationUtils;
import android.view.animation.Interpolator;

/** Like Scroller, but a fling may go over the edge of the content, and comes back from there. */
public class OverScroller {
    private static final int DEFAULT_DURATION = 250;

    private final Axis mX;
    private final Axis mY;
    private final Interpolator mInterpolator;
    private final boolean mFlywheel;
    private boolean mFling;

    public OverScroller(Context context) {
        this(context, null);
    }

    public OverScroller(Context context, Interpolator interpolator) {
        this(context, interpolator, true);
    }

    /** With flywheel, a fling in the direction of one that still goes on adds to its speed. @hide */
    public OverScroller(Context context, Interpolator interpolator, boolean flywheel) {
        mInterpolator = interpolator == null ? ScrollCurves.VISCOUS : interpolator;
        mFlywheel = flywheel;
        mX = new Axis(context);
        mY = new Axis(context);
    }

    /** The coefficients have had no effect since Android 3. */
    @Deprecated
    public OverScroller(Context context, Interpolator interpolator, float bounceCoefficientX, float bounceCoefficientY) {
        this(context, interpolator, true);
    }

    @Deprecated
    public OverScroller(Context context, Interpolator interpolator, float bounceCoefficientX, float bounceCoefficientY,
            boolean flywheel) {
        this(context, interpolator, flywheel);
    }

    public final void setFriction(float friction) {
        mX.mCurves.setFriction(friction);
        mY.mCurves.setFriction(friction);
    }

    public final boolean isFinished() {
        return mX.mFinished && mY.mFinished;
    }

    public final void forceFinished(boolean finished) {
        mX.mFinished = mY.mFinished = finished;
    }

    public final int getCurrX() {
        return mX.mCurrent;
    }

    public final int getCurrY() {
        return mY.mCurrent;
    }

    public float getCurrVelocity() {
        return (float) Math.hypot(mX.mSpeed, mY.mSpeed);
    }

    public final int getStartX() {
        return mX.mStart;
    }

    public final int getStartY() {
        return mY.mStart;
    }

    public final int getFinalX() {
        return mX.mFinal;
    }

    public final int getFinalY() {
        return mY.mFinal;
    }

    /** @hide */
    public final int getDuration() {
        return Math.max(mX.mDuration, mY.mDuration);
    }

    /** @hide */
    public void extendDuration(int extend) {
        mX.extend(extend);
        mY.extend(extend);
    }

    /** @hide */
    public void setFinalX(int newX) {
        mX.setFinal(newX);
    }

    /** @hide */
    public void setFinalY(int newY) {
        mY.setFinal(newY);
    }

    /** Moves on to the present time. False once the end was reached and told. */
    public boolean computeScrollOffset() {
        if (isFinished()) return false;
        if (mFling) {
            mX.step();
            mY.step();
            return true;
        }
        final long passed = AnimationUtils.currentAnimationTimeMillis() - mX.mStartTime;
        if (passed >= mX.mDuration) {
            abortAnimation();
            return true;
        }
        final float way = mInterpolator.getInterpolation(passed / (float) mX.mDuration);
        final float before = mInterpolator.getInterpolation((passed - 1) / (float) mX.mDuration);
        mX.scroll(way, before);
        mY.scroll(way, before);
        return true;
    }

    public void startScroll(int startX, int startY, int dx, int dy) {
        startScroll(startX, startY, dx, dy, DEFAULT_DURATION);
    }

    public void startScroll(int startX, int startY, int dx, int dy, int duration) {
        mFling = false;
        mX.startScroll(startX, dx, duration);
        mY.startScroll(startY, dy, duration);
    }

    /** Back into the valid range. False if it is there already. */
    public boolean springBack(int startX, int startY, int minX, int maxX, int minY, int maxY) {
        mFling = true;
        final boolean x = mX.springBack(startX, minX, maxX), y = mY.springBack(startY, minY, maxY);
        return x || y;
    }

    public void fling(int startX, int startY, int velocityX, int velocityY, int minX, int maxX, int minY, int maxY) {
        fling(startX, startY, velocityX, velocityY, minX, maxX, minY, maxY, 0, 0);
    }

    public void fling(int startX, int startY, int velocityX, int velocityY, int minX, int maxX, int minY, int maxY,
            int overX, int overY) {
        if (mFlywheel && !isFinished() && Math.signum(velocityX) == Math.signum(mX.mSpeed)
                && Math.signum(velocityY) == Math.signum(mY.mSpeed)) {
            velocityX += mX.mSpeed;
            velocityY += mY.mSpeed;
        }
        mFling = true;
        mX.fling(startX, velocityX, minX, maxX, overX);
        mY.fling(startY, velocityY, minY, maxY, overY);
    }

    public void notifyHorizontalEdgeReached(int startX, int finalX, int overX) {
        mX.edgeReached(startX, finalX, overX);
    }

    public void notifyVerticalEdgeReached(int startY, int finalY, int overY) {
        mY.edgeReached(startY, finalY, overY);
    }

    /** Whether it is behind an edge at the moment, or on the way back from there. */
    public boolean isOverScrolled() {
        return mX.isOver() || mY.isOver();
    }

    /** At once to the end. */
    public void abortAnimation() {
        mX.finish();
        mY.finish();
    }

    /** @hide */
    public int timePassed() {
        return (int) (AnimationUtils.currentAnimationTimeMillis() - Math.min(mX.mStartTime, mY.mStartTime));
    }

    /** @hide */
    public boolean isScrollingInDirection(float xvel, float yvel) {
        return !isFinished() && Math.signum(xvel) == Math.signum(mX.mFinal - mX.mStart)
                && Math.signum(yvel) == Math.signum(mY.mFinal - mY.mStart);
    }

    /**
     * One direction. A fling slows down along FLING. If the edge comes first, the rest of its speed carries it
     * along OVER, a throw against a constant pull, to its furthest point, and BACK leads to the edge again.
     */
    private static final class Axis {
        private static final int FLING = 0;
        private static final int BACK = 1;
        private static final int OVER = 2;
        private static final float PULL = 2000;  // px/s^2

        final ScrollCurves mCurves;
        int mStart;
        int mCurrent;
        int mFinal;
        float mSpeed;  // at the moment, px/s
        long mStartTime;
        int mDuration;
        boolean mFinished = true;
        private int mCurve = FLING;
        private int mVelocity;  // at the start of the curve; of BACK only the sign counts
        private float mPull;
        private int mOver;  // the longest way over the edge
        // The whole fling, which an edge may cut short.
        private int mFlingDuration;
        private int mFlingDistance;

        Axis(Context context) {
            mCurves = new ScrollCurves(context);
        }

        boolean isOver() {
            return !mFinished && mCurve != FLING;
        }

        void finish() {
            mCurrent = mFinal;
            mFinished = true;
        }

        private void begin(int start, int duration) {
            mCurrent = mStart = start;
            mDuration = duration;
            mStartTime = AnimationUtils.currentAnimationTimeMillis();
        }

        void startScroll(int start, int distance, int duration) {
            begin(start, duration);
            mFinal = start + distance;
            mFinished = false;
            mPull = 0;
            mVelocity = 0;
        }

        void scroll(float way, float before) {
            final int distance = mFinal - mStart;
            mCurrent = mStart + Math.round(way * distance);
            mSpeed = 1000 * (way - before) * distance;
        }

        void setFinal(int position) {
            mFinal = position;
            mFlingDistance = mFinal - mStart;
            mFinished = false;
        }

        void extend(int milliseconds) {
            mDuration = mFlingDuration = (int) (AnimationUtils.currentAnimationTimeMillis() - mStartTime) + milliseconds;
            mFinished = false;
        }

        boolean springBack(int start, int min, int max) {
            begin(start, 0);
            mFinal = start;
            mVelocity = 0;
            mFinished = start >= min && start <= max;
            if (!mFinished) back(start, start < min ? min : max);
            return !mFinished;
        }

        /** The curve from behind the edge to it. The time runs already. */
        private void back(int start, int edge) {
            final int over = start - edge;
            mCurve = BACK;
            mFinished = false;
            mCurrent = mStart = start;
            mFinal = edge;
            mPull = pull(over);
            mVelocity = -over;
            mOver = Math.abs(over);
            mDuration = (int) (1000 * Math.sqrt(-2.0 * over / mPull));
        }

        private static float pull(int velocity) {
            return velocity > 0 ? -PULL : PULL;
        }

        void fling(int start, int velocity, int min, int max, int over) {
            begin(start, 0);
            mOver = over;
            mFinished = false;
            mSpeed = mVelocity = velocity;
            mFlingDuration = 0;
            if (start > max || start < min) {
                fromBehind(start, min, max, velocity);
                return;
            }
            mCurve = FLING;
            double distance = 0;
            if (velocity != 0) {
                mDuration = mFlingDuration = mCurves.flingDuration(velocity);
                distance = mCurves.flingDistance(velocity);
            }
            mFlingDistance = (int) (distance * Math.signum(velocity));
            mFinal = start + mFlingDistance;
            if (mFinal < min) cut(min);
            if (mFinal > max) cut(max);
        }

        /** The fling ends at this edge: only the time until there. */
        private void cut(int edge) {
            final float part = Math.abs((float) (edge - mStart) / (mFinal - mStart));
            final int i = (int) (ScrollCurves.SAMPLES * part);
            if (i < ScrollCurves.SAMPLES) {
                final float from = (float) i / ScrollCurves.SAMPLES, to = (float) (i + 1) / ScrollCurves.SAMPLES;
                mDuration *= ScrollCurves.TIME[i] + (part - from) / (to - from) * (ScrollCurves.TIME[i + 1] - ScrollCurves.TIME[i]);
            }
            mFinal = edge;
        }

        /** A fling that starts behind an edge: further out, back in and on, or only back to the edge. */
        private void fromBehind(int start, int min, int max, int velocity) {
            if (start > min && start < max) {  // told of an edge that is none
                mFinished = true;
                return;
            }
            final boolean end = start > max;
            final int edge = end ? max : min, behind = start - edge;
            if (behind * velocity >= 0) {
                // As if it had been thrown from the edge, some time ago.
                mPull = pull(velocity == 0 ? behind : velocity);
                final float toTop = -velocity / mPull, height = (float) velocity * velocity / 2 / Math.abs(mPull);
                final float whole = (float) Math.sqrt(2.0 * (height + (float) Math.abs(behind)) / Math.abs(mPull));
                mStartTime -= (int) (1000 * (whole - toTop));
                mCurrent = mStart = edge;
                mVelocity = (int) (-mPull * whole);
                over();
            } else if (mCurves.flingDistance(velocity) > Math.abs(behind)) {
                fling(start, velocity, end ? min : start, end ? start : max, mOver);
            } else {
                back(start, edge);
            }
        }

        void edgeReached(int start, int edge, int over) {
            if (mCurve != FLING) return;
            mOver = over;
            mStartTime = AnimationUtils.currentAnimationTimeMillis();
            fromBehind(start, edge, edge, (int) mSpeed);
        }

        /** Over the edge at mStart with mVelocity, no further than mOver: a stronger pull holds it there. */
        private void over() {
            final float square = (float) mVelocity * mVelocity;
            float distance = square / (2 * Math.abs(mPull));
            if (distance > mOver) {
                mPull = -Math.signum(mVelocity) * square / (2 * mOver);
                distance = mOver;
            }
            mOver = (int) distance;
            mCurve = OVER;
            mFinal = mStart + (int) (mVelocity > 0 ? distance : -distance);
            mDuration = -(int) (1000 * mVelocity / mPull);
        }

        /** Moves on to the present time, on the next curve if this one is over. */
        void step() {
            if (mFinished || move()) return;
            if (mCurve == FLING && mDuration < mFlingDuration) {
                mStartTime += mDuration;
                mCurrent = mStart = mFinal;
                mVelocity = (int) mSpeed;
                mPull = pull(mVelocity);
                over();
            } else if (mCurve == OVER) {
                mStartTime += mDuration;
                back(mFinal, mStart);
            } else {
                finish();
                return;
            }
            move();
        }

        /** False if the curve ended before now. */
        private boolean move() {
            final long passed = AnimationUtils.currentAnimationTimeMillis() - mStartTime;
            if (passed == 0) return mDuration > 0;
            if (passed > mDuration) return false;
            final double distance;
            if (mCurve == FLING) {
                final float t = (float) passed / mFlingDuration;
                distance = ScrollCurves.flingWay(t) * mFlingDistance;
                mSpeed = ScrollCurves.flingSpeed(t) * mFlingDistance / mFlingDuration * 1000;
            } else if (mCurve == OVER) {
                final float t = passed / 1000f;
                distance = mVelocity * t + mPull * t * t / 2;
                mSpeed = mVelocity + mPull * t;
            } else {
                final float t = (float) passed / mDuration, square = t * t, sign = Math.signum(mVelocity);
                distance = sign * mOver * (3 * square - 2 * t * square);
                mSpeed = sign * mOver * 6 * (square - t);
            }
            mCurrent = mStart + (int) Math.round(distance);
            return true;
        }
    }
}
