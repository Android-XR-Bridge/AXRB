package android.view;

/**
 * Pointer velocity from recent samples: the slope at the newest one of a
 * parabola through the last 100 ms of positions, by least squares, as Android
 * does it for touches ("lsq2").
 */
public final class VelocityTracker {
    private static final int HISTORY = 20;
    private static final long HORIZON_MS = 100;
    /** Without news for longer than this, the pointer stood still. */
    private static final long STOPPED_MS = 40;

    private final long[] mTimes = new long[HISTORY];
    private final float[] mX = new float[HISTORY];
    private final float[] mY = new float[HISTORY];
    private int mCount;
    private int mHead;
    private float mXVelocity;
    private float mYVelocity;

    private VelocityTracker() {}

    public static VelocityTracker obtain() {
        return new VelocityTracker();
    }

    public void recycle() {
        clear();
    }

    public void clear() {
        mCount = 0;
        mHead = 0;
        mXVelocity = 0;
        mYVelocity = 0;
    }

    public void addMovement(MotionEvent event) {
        final int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_HOVER_ENTER) clear();
        // The end of a touch repeats the last position: that is not a movement that became slower.
        if (action != MotionEvent.ACTION_DOWN && action != MotionEvent.ACTION_MOVE
                && action != MotionEvent.ACTION_HOVER_ENTER && action != MotionEvent.ACTION_HOVER_MOVE) {
            stopped(event.getEventTime());
            return;
        }
        // Samples are in raw (window) coordinates so that scrolling the view
        // under the pointer does not feed back into the velocity.
        for (int i = 0; i < event.getHistorySize(); i++) {
            add(event.getHistoricalEventTime(i), event.getHistoricalRawX(i), event.getHistoricalRawY(i));
        }
        add(event.getEventTime(), event.getRawX(), event.getRawY());
    }

    private int newest() {
        return (mHead - 1 + HISTORY) % HISTORY;
    }

    /** Forgets the movement before a pause that ends at `time`. */
    private void stopped(long time) {
        if (mCount > 0 && time - mTimes[newest()] > STOPPED_MS) mCount = 0;
    }

    private void add(long time, float x, float y) {
        stopped(time);
        if (mCount > 0 && time == mTimes[newest()]) {
            mHead = newest();
            mCount--;
        }
        mTimes[mHead] = time;
        mX[mHead] = x;
        mY[mHead] = y;
        mHead = (mHead + 1) % HISTORY;
        if (mCount < HISTORY) mCount++;
    }

    public void computeCurrentVelocity(int units) {
        computeCurrentVelocity(units, Float.MAX_VALUE);
    }

    public void computeCurrentVelocity(int units, float maxVelocity) {
        mXVelocity = clamp((float) (slope(mX) * units), maxVelocity);
        mYVelocity = clamp((float) (slope(mY) * units), maxVelocity);
    }

    /** Pixels per millisecond at the newest sample. */
    private double slope(float[] positions) {
        final int newest = (mHead - 1 + HISTORY) % HISTORY;
        // Sums of powers of the time and of their products with the way from the newest position.
        double t1 = 0, t2 = 0, t3 = 0, t4 = 0, p = 0, tp = 0, t2p = 0;
        int n = 0;
        while (n < mCount) {
            final int i = (newest - n + HISTORY) % HISTORY;
            final double t = mTimes[i] - mTimes[newest], way = positions[i] - positions[newest], square = t * t;
            if (t < -HORIZON_MS) break;
            t1 += t;
            t2 += square;
            t3 += t * square;
            t4 += square * square;
            p += way;
            tp += t * way;
            t2p += square * way;
            n++;
        }
        if (n < 2) return 0;
        if (n == 2) return p / t1;  // a line
        // The same sums, measured from the averages.
        final double tt = t2 - t1 * t1 / n, tq = t3 - t1 * t2 / n, qq = t4 - t2 * t2 / n;
        final double ty = tp - t1 * p / n, qy = t2p - t2 * p / n;
        return (ty * qq - qy * tq) / (tt * qq - tq * tq);
    }

    private static float clamp(float v, float max) {
        if (v > max) return max;
        if (v < -max) return -max;
        return v;
    }

    public float getXVelocity() {
        return mXVelocity;
    }

    public float getYVelocity() {
        return mYVelocity;
    }

    public float getXVelocity(int id) {
        return id == 0 ? mXVelocity : 0;
    }

    public float getYVelocity(int id) {
        return id == 0 ? mYVelocity : 0;
    }
}
