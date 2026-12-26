package android.widget;

import android.content.Context;
import android.hardware.SensorManager;
import android.view.ViewConfiguration;
import android.view.animation.Interpolator;

/**
 * The curves that Scroller and OverScroller share, with Android's numbers, so
 * that a list stops where and when it stops there.
 *
 * Runtime-internal (hidden on Android).
 */
final class ScrollCurves {
    static final int SAMPLES = 100;
    /** Of a fling: the part of the way after i / SAMPLES of the time, and the part of the time after i / SAMPLES of the way. */
    private static final float[] WAY = new float[SAMPLES + 1];
    static final float[] TIME = new float[SAMPLES + 1];

    private static final float INFLEXION = 0.35f;
    private static final float[] TIME_CURVE = {0.5f * INFLEXION, 1 - (1 - INFLEXION)};
    private static final float[] WAY_CURVE = {0.5f, 1};
    private static final float SLOWING = (float) (Math.log(0.78) / Math.log(0.9));

    static {
        sample(TIME_CURVE, WAY_CURVE, WAY);
        sample(WAY_CURVE, TIME_CURVE, TIME);
    }

    private float mFriction = ViewConfiguration.getScrollFriction();
    private final float mPixels;  // gravity in px/s^2, tuned

    ScrollCurves(Context context) {
        mPixels = gravity(context) * 0.84f;
    }

    /** Of the earth, in pixels of this display: 39.37 inches are a metre. */
    static float gravity(Context context) {
        return SensorManager.GRAVITY_EARTH * 39.37f * (context.getResources().getDisplayMetrics().density * 160);
    }

    /** A cubic Bezier curve from 0 to 1 with these two control values. */
    private static float bezier(float[] control, float t) {
        return 3 * t * (1 - t) * ((1 - t) * control[0] + t * control[1]) + t * t * t;
    }

    /** to[i] = the value of y where x is i / SAMPLES. */
    private static void sample(float[] x, float[] y, float[] to) {
        float low = 0;
        for (int i = 0; i < SAMPLES; i++) {
            final float want = (float) i / SAMPLES;
            float high = 1, t, got;
            while (true) {
                t = low + (high - low) / 2;
                got = bezier(x, t);
                if (Math.abs(got - want) < 1E-5) break;
                if (got > want) high = t;
                else low = t;
            }
            to[i] = bezier(y, t);
        }
        to[SAMPLES] = 1;
    }

    void setFriction(float friction) {
        mFriction = friction;
    }

    private double energy(float velocity) {
        return Math.log(INFLEXION * Math.abs(velocity) / (mFriction * mPixels));
    }

    /** How far a fling goes, in pixels. */
    double flingDistance(float velocity) {
        return mFriction * mPixels * Math.exp(SLOWING / (SLOWING - 1.0) * energy(velocity));
    }

    /** How long a fling takes, in milliseconds. */
    int flingDuration(float velocity) {
        return (int) (1000 * Math.exp(energy(velocity) / (SLOWING - 1.0)));
    }

    /** The speed of a fling after the part t of its time, 1 = the whole way in the whole time. */
    static float flingSpeed(float t) {
        final int i = (int) (SAMPLES * t);
        return i < SAMPLES ? (WAY[i + 1] - WAY[i]) / ((float) (i + 1) / SAMPLES - (float) i / SAMPLES) : 0;
    }

    /** The part of the way that a fling has done after the part t of its time. */
    static float flingWay(float t) {
        final int i = (int) (SAMPLES * t);
        return i < SAMPLES ? WAY[i] + (t - (float) i / SAMPLES) * flingSpeed(t) : 1;
    }

    /** The usual way to a target: like something pushed through a thick liquid. */
    static final Interpolator VISCOUS = new Interpolator() {
        private final float mScale = 1 / curve(1);
        private final float mRest = 1 - mScale * curve(1);

        private float curve(float x) {
            x *= 8;
            if (x < 1) return x - (1 - (float) Math.exp(-x));
            final float start = (float) Math.exp(-1);
            return start + (1 - (float) Math.exp(1 - x)) * (1 - start);
        }

        @Override
        public float getInterpolation(float input) {
            final float at = mScale * curve(input);
            return at > 0 ? at + mRest : at;
        }
    };
}
