package android.view.animation;

import android.content.Context;
import android.content.res.TypedArray;
import android.graphics.Path;
import android.util.AttributeSet;
import android.util.PathParser;
import android.view.InflateException;

/** A curve from (0,0) to (1,1), which x values never run back on: followed by lines, as Android does. */
public class PathInterpolator extends BaseInterpolator {
    private static final float ERROR = 0.002f;

    private float[] mX;
    private float[] mY;

    public PathInterpolator(Path path) {
        follow(path);
    }

    public PathInterpolator(float controlX, float controlY) {
        follow(quad(controlX, controlY));
    }

    public PathInterpolator(float controlX1, float controlY1, float controlX2, float controlY2) {
        follow(cubic(controlX1, controlY1, controlX2, controlY2));
    }

    public PathInterpolator(Context context, AttributeSet attrs) {
        final TypedArray a = context.obtainStyledAttributes(attrs, android.R.styleable.PathInterpolator);
        try {
            follow(read(a));
        } finally {
            a.recycle();
        }
    }

    private static Path read(TypedArray a) {
        if (a.hasValue(android.R.styleable.PathInterpolator_pathData)) {
            return PathParser.createPathFromPathData(a.getString(android.R.styleable.PathInterpolator_pathData));
        }
        if (!a.hasValue(android.R.styleable.PathInterpolator_controlX1) || !a.hasValue(android.R.styleable.PathInterpolator_controlY1)) {
            throw new InflateException("pathInterpolator requires the controlX1 and controlY1 attributes");
        }
        final float x1 = a.getFloat(android.R.styleable.PathInterpolator_controlX1, 0);
        final float y1 = a.getFloat(android.R.styleable.PathInterpolator_controlY1, 0);
        final boolean cubic = a.hasValue(android.R.styleable.PathInterpolator_controlX2);
        if (cubic != a.hasValue(android.R.styleable.PathInterpolator_controlY2)) {
            throw new InflateException("pathInterpolator requires both controlX2 and controlY2 for cubic Beziers.");
        }
        if (!cubic) return quad(x1, y1);
        return cubic(x1, y1, a.getFloat(android.R.styleable.PathInterpolator_controlX2, 0),
                a.getFloat(android.R.styleable.PathInterpolator_controlY2, 0));
    }

    private static Path quad(float x, float y) {
        final Path path = new Path();
        path.moveTo(0, 0);
        path.quadTo(x, y, 1, 1);
        return path;
    }

    private static Path cubic(float x1, float y1, float x2, float y2) {
        final Path path = new Path();
        path.moveTo(0, 0);
        path.cubicTo(x1, y1, x2, y2, 1, 1);
        return path;
    }

    private void follow(Path path) {
        final float[] points = path.approximate(ERROR);  // how far along, x and y of each
        final int n = points.length / 3;
        if (points[1] != 0 || points[2] != 0 || points[3 * n - 2] != 1 || points[3 * n - 1] != 1) {
            throw new IllegalArgumentException("The Path must start at (0,0) and end at (1,1)");
        }
        mX = new float[n];
        mY = new float[n];
        for (int i = 0; i < n; i++) {
            mX[i] = points[3 * i + 1];
            mY[i] = points[3 * i + 2];
            if (i == 0) continue;
            if (points[3 * i] == points[3 * i - 3] && mX[i] != mX[i - 1]) {
                throw new IllegalArgumentException("The Path cannot have discontinuity in the X axis.");
            }
            if (mX[i] < mX[i - 1]) throw new IllegalArgumentException("The Path cannot loop back on itself.");
        }
    }

    @Override
    public float getInterpolation(float t) {
        if (t <= 0) return 0;
        if (t >= 1) return 1;
        int low = 0;
        int high = mX.length - 1;
        while (high - low > 1) {
            final int middle = (low + high) >>> 1;
            if (t < mX[middle]) high = middle; else low = middle;
        }
        final float range = mX[high] - mX[low];
        return range == 0 ? mY[low] : mY[low] + (t - mX[low]) / range * (mY[high] - mY[low]);
    }
}
