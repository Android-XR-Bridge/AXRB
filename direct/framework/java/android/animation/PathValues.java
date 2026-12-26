package android.animation;

import android.graphics.Path;
import android.graphics.PointF;

/** Runtime-internal: the points along a path, by the share of its length. */
final class PathValues {
    private static final float ERROR = 0.5f;  // pixels, as on Android

    private final float[] mPoints;  // how far along, x and y of each

    PathValues(Path path) {
        if (path == null || path.isEmpty()) throw new IllegalArgumentException("The path must not be null or empty");
        mPoints = path.approximate(ERROR);
    }

    /** Beyond the ends (an interpolator that overshoots) it goes on straight. */
    void at(float fraction, PointF out) {
        final int last = mPoints.length - 3;
        if (fraction == 0 || fraction == 1) {  // exactly the ends, also if others are as far along
            final int end = fraction == 0 ? 0 : last;
            out.set(mPoints[end + 1], mPoints[end + 2]);
            return;
        }
        int low = 0;
        int high = last / 3;
        while (high - low > 1) {
            final int middle = (low + high) >>> 1;
            if (fraction < mPoints[3 * middle]) high = middle; else low = middle;
        }
        low *= 3;
        high *= 3;
        final float from = mPoints[low];
        final float to = mPoints[high];
        final float t = to != from ? (fraction - from) / (to - from) : fraction < to ? 0 : 1;
        out.set(mPoints[low + 1] + t * (mPoints[high + 1] - mPoints[low + 1]), mPoints[low + 2] + t * (mPoints[high + 2] - mPoints[low + 2]));


    }
}
