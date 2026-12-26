package android.graphics;

import java.util.ConcurrentModificationException;
import java.util.Iterator;

/** Goes through a path's verbs and points. Arcs, ovals and conics come as the cubics that Path makes of them, so never VERB_CONIC. */
public class PathIterator implements Iterator<PathIterator.Segment> {
    public static final int VERB_MOVE = 0;
    public static final int VERB_LINE = 1;
    public static final int VERB_QUAD = 2;
    public static final int VERB_CONIC = 3;
    public static final int VERB_CUBIC = 4;
    public static final int VERB_CLOSE = 5;
    public static final int VERB_DONE = 6;

    private static final int POINTS = 8;

    private final Path mPath;
    private final int mGeneration;
    private int mAt;            // in the path's ops
    private int mFound = -1;    // the verb that hasNext() has read already
    private final float[] mPoints = new float[POINTS];
    private float mLastX, mLastY, mStartX, mStartY;

    PathIterator(Path path) {
        mPath = path;
        mGeneration = path.getGenerationId();
    }

    /** points: the point before it first (but for a move), then the verb's own. */
    public int next(float[] points, int offset) {
        if (points.length < offset + POINTS) throw new ArrayIndexOutOfBoundsException("points array must be able to hold at least 8 entries");
        final int verb = take();
        System.arraycopy(mPoints, 0, points, offset, POINTS);
        return verb;
    }

    @Override
    public Segment next() {
        final int verb = take();
        return new Segment(verb, mPoints.clone(), 0);
    }

    @Override
    public boolean hasNext() {
        if (mFound < 0) mFound = read();
        return mFound != VERB_DONE;
    }

    /** The next verb. After hasNext() it is the one after that, as on Android. */
    public int peek() {
        check();
        return mAt >= mPath.mCount ? VERB_DONE : verb((int) mPath.mOps[mAt]);
    }

    private int take() {
        final int verb = mFound < 0 ? read() : mFound;
        mFound = -1;
        return verb;
    }

    private void check() {
        if (mGeneration != mPath.getGenerationId()) throw new ConcurrentModificationException("Iterator cannot be used on modified Path");
    }

    private static int verb(int own) {
        return own == Path.VERB_CUBIC ? VERB_CUBIC : own == Path.VERB_CLOSE ? VERB_CLOSE : own;
    }

    private int read() {
        check();
        if (mAt >= mPath.mCount) return VERB_DONE;
        final int own = (int) mPath.mOps[mAt++], n = Path.coords(own);
        if (own == Path.VERB_MOVE) {
            mPoints[0] = mLastX = mStartX = mPath.mOps[mAt];
            mPoints[1] = mLastY = mStartY = mPath.mOps[mAt + 1];
        } else if (own == Path.VERB_CLOSE) {
            mLastX = mStartX;
            mLastY = mStartY;
        } else {
            mPoints[0] = mLastX;
            mPoints[1] = mLastY;
            System.arraycopy(mPath.mOps, mAt, mPoints, 2, n);
            mLastX = mPoints[n];
            mLastY = mPoints[n + 1];
        }
        mAt += n;
        return verb(own);
    }

    public static class Segment {
        private final int mVerb;
        private final float[] mPoints;
        private final float mConicWeight;

        Segment(int verb, float[] points, float conicWeight) {
            mVerb = verb;
            mPoints = points;
            mConicWeight = conicWeight;
        }

        public int getVerb() {
            return mVerb;
        }

        public float[] getPoints() {
            return mPoints;
        }

        public float getConicWeight() {
            return mConicWeight;
        }
    }
}
