package android.graphics;

import java.util.Arrays;

/**
 * Lengths, positions and directions along a path, one contour at a time. As on Android a curve is halved until each piece is at most
 * about half a unit away from a straight line, and its length is the sum of these lines; so the numbers are Android's, a little below the
 * exact ones. Distances between two pieces' ends are spread evenly over the curve's parameter.
 */
public class PathMeasure {
    public static final int POSITION_MATRIX_FLAG = 0x01;
    public static final int TANGENT_MATRIX_FLAG = 0x02;

    private static final float TOLERANCE = 0.5f;
    private static final int MAX_HALVINGS = 20;
    private static final int CURVE = 8;  // floats of a curve: start, up to two control points, end

    // A copy of the path's verbs and points, and where the next contour starts.
    private float[] mOps = new float[0];
    private int mCount, mNext;
    private boolean mForceClosed;

    // The current contour's lines and curves ...
    private float[] mCurves = new float[8 * CURVE];
    private int[] mVerbs = new int[8];
    private int mCurveCount;
    // ... and the pieces they are cut into: the distance from the contour's start to the piece's end, the curve and its parameter there.
    private float[] mEnds = new float[32];
    private float[] mParams = new float[32];
    private int[] mCurveOf = new int[32];
    private int mPieces;
    private double mSum;
    private float mLength;
    private boolean mClosed;

    public PathMeasure() {}

    public PathMeasure(Path path, boolean forceClosed) {
        setPath(path, forceClosed);
    }

    /** The path as it is now: later changes of it are not seen. */
    public void setPath(Path path, boolean forceClosed) {
        mCount = path != null ? path.mCount : 0;
        if (mOps.length < mCount) mOps = new float[mCount];
        if (path != null) System.arraycopy(path.mOps, 0, mOps, 0, mCount);
        float finite = 0;
        for (int i = 0; i < mCount; i++) finite *= mOps[i];
        if (finite != 0) mCount = 0;  // NaN: a point is not finite, and then there is nothing to measure
        mForceClosed = forceClosed;
        mNext = 0;
        nextContour();
    }

    /** Goes to the next contour that has a length. */
    public boolean nextContour() {
        while (mNext < mCount) {
            if (readContour()) return true;
        }
        mPieces = 0;
        mLength = 0;
        mClosed = false;
        return false;
    }

    public float getLength() {
        return mLength;
    }

    public boolean isClosed() {
        return mClosed;
    }

    public boolean getPosTan(float distance, float[] pos, float[] tan) {
        if (pos != null && pos.length < 2 || tan != null && tan.length < 2) throw new ArrayIndexOutOfBoundsException();
        if (mPieces == 0 || Float.isNaN(distance)) return false;
        distance = Math.max(0, Math.min(mLength, distance));
        final int piece = pieceAt(distance);
        final float t = paramAt(piece, distance);
        if (pos != null) position(mCurveOf[piece], t, pos);
        if (tan != null) tangent(mCurveOf[piece], t, tan);
        return true;
    }

    public boolean getMatrix(float distance, Matrix matrix, int flags) {
        if (matrix == null) throw new NullPointerException("matrix");
        final float[] pos = new float[2], tan = new float[2];
        if (!getPosTan(distance, pos, tan)) return false;
        if ((flags & TANGENT_MATRIX_FLAG) != 0) matrix.setSinCos(tan[1], tan[0]); else matrix.reset();
        if ((flags & POSITION_MATRIX_FLAG) != 0) matrix.postTranslate(pos[0], pos[1]);
        return true;
    }

    /** Appends the part between two distances to dst. */
    public boolean getSegment(float startD, float stopD, Path dst, boolean startWithMoveTo) {
        if (dst == null) throw new NullPointerException("dst");
        startD = startD < 0 ? 0 : startD;
        stopD = stopD > mLength ? mLength : stopD;
        if (!(startD < stopD) || mPieces == 0) return false;
        int piece = pieceAt(startD);
        final int last = pieceAt(stopD);
        final float stop = paramAt(last, stopD);
        float t = paramAt(piece, startD);
        if (startWithMoveTo) {
            final float[] pos = new float[2];
            position(mCurveOf[piece], t, pos);
            dst.moveTo(pos[0], pos[1]);
        }
        while (mCurveOf[piece] != mCurveOf[last]) {
            final int curve = mCurveOf[piece];
            append(dst, curve, t, 1);
            t = 0;
            do piece++; while (mCurveOf[piece] == curve);
        }
        append(dst, mCurveOf[last], t, stop);
        return true;
    }

    // --- reading a contour -----------------------------------------------------------------

    private boolean readContour() {
        final float[] ops = mOps;
        mCurveCount = mPieces = 0;
        mSum = 0;
        boolean closed = mForceClosed;
        int i = mNext;  // Every contour of a Path starts with a move.
        final float startX = ops[i + 1], startY = ops[i + 2];
        float x = startX, y = startY;
        i += 3;
        while (i < mCount && ops[i] != Path.VERB_MOVE) {
            switch ((int) ops[i]) {
                case Path.VERB_LINE:
                    line(x, y, x = ops[i + 1], y = ops[i + 2]);
                    i += 3;
                    break;
                case Path.VERB_QUAD:
                    quad(curve(Path.VERB_QUAD, x, y, ops, i + 1, 4), x, y, ops[i + 1], ops[i + 2], x = ops[i + 3], y = ops[i + 4], 1, 0);
                    i += 5;
                    break;
                case Path.VERB_CUBIC:
                    cubic(curve(Path.VERB_CUBIC, x, y, ops, i + 1, 6), x, y, ops[i + 1], ops[i + 2], ops[i + 3], ops[i + 4], x = ops[i + 5], y = ops[i + 6], 1, 0);
                    i += 7;
                    break;
                default:
                    closed = true;
                    i++;
                    break;
            }
        }
        mNext = i;
        if (closed) line(x, y, startX, startY);
        mClosed = closed;
        mLength = mPieces > 0 ? mEnds[mPieces - 1] : 0;
        return mPieces > 0 && mLength != Float.POSITIVE_INFINITY;
    }

    /** Keeps a line or a curve; returns its number. */
    private int curve(int verb, float x, float y, float[] points, int at, int count) {
        final int c = mCurveCount++;
        if (c == mVerbs.length) {
            mVerbs = Arrays.copyOf(mVerbs, c * 2);
            mCurves = Arrays.copyOf(mCurves, c * 2 * CURVE);
        }
        mVerbs[c] = verb;
        mCurves[c * CURVE] = x;
        mCurves[c * CURVE + 1] = y;
        System.arraycopy(points, at, mCurves, c * CURVE + 2, count);
        return c;
    }

    private void line(float x0, float y0, float x1, float y1) {
        final int before = mPieces;
        piece(mCurveCount, x0, y0, x1, y1, 1);
        if (mPieces != before) curve(Path.VERB_LINE, x0, y0, new float[] {x1, y1}, 0, 2);
    }

    /** The straight line for a curve's part that ends at t. One without a length is left out. */
    private void piece(int curve, float x0, float y0, float x1, float y1, float t) {
        final float dx = x1 - x0, dy = y1 - y0;
        mSum += Math.sqrt((double) dx * dx + (double) dy * dy);
        final float end = (float) mSum;
        if (!(end > (mPieces > 0 ? mEnds[mPieces - 1] : 0))) return;
        if (mPieces == mEnds.length) {
            mEnds = Arrays.copyOf(mEnds, mPieces * 2);
            mParams = Arrays.copyOf(mParams, mPieces * 2);
            mCurveOf = Arrays.copyOf(mCurveOf, mPieces * 2);
        }
        mEnds[mPieces] = end;
        mParams[mPieces] = t;
        mCurveOf[mPieces++] = curve;
    }

    private static boolean far(float x, float y) {
        return Math.max(Math.abs(x), Math.abs(y)) > TOLERANCE;
    }

    /** The part of a curve that ends at t and is 1 / 2^halvings of it. */
    private void quad(int curve, float x0, float y0, float x1, float y1, float x2, float y2, float t, int halvings) {
        // How far the curve's middle is from the middle of the line between its ends.
        if (halvings < MAX_HALVINGS && far(x1 / 2 - (x0 + x2) / 4, y1 / 2 - (y0 + y2) / 4)) {
            final float ax = (x0 + x1) / 2, ay = (y0 + y1) / 2, bx = (x1 + x2) / 2, by = (y1 + y2) / 2, mx = (ax + bx) / 2, my = (ay + by) / 2;
            halvings++;
            quad(curve, x0, y0, ax, ay, mx, my, t - 1f / (1 << halvings), halvings);
            quad(curve, mx, my, bx, by, x2, y2, t, halvings);
        } else {
            piece(curve, x0, y0, x2, y2, t);
        }
    }

    private void cubic(int curve, float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, float t, int halvings) {
        // How far the control points are from the thirds of the line between the ends.
        final float dx = (x3 - x0) / 3, dy = (y3 - y0) / 3;
        if (halvings < MAX_HALVINGS && (far(x1 - (x0 + dx), y1 - (y0 + dy)) || far(x2 - (x0 + 2 * dx), y2 - (y0 + 2 * dy)))) {
            final float ax = (x0 + x1) / 2, ay = (y0 + y1) / 2, bx = (x1 + x2) / 2, by = (y1 + y2) / 2, cx = (x2 + x3) / 2, cy = (y2 + y3) / 2;
            final float abx = (ax + bx) / 2, aby = (ay + by) / 2, bcx = (bx + cx) / 2, bcy = (by + cy) / 2, mx = (abx + bcx) / 2, my = (aby + bcy) / 2;
            halvings++;
            cubic(curve, x0, y0, ax, ay, abx, aby, mx, my, t - 1f / (1 << halvings), halvings);
            cubic(curve, mx, my, bcx, bcy, cx, cy, x3, y3, t, halvings);
        } else {
            piece(curve, x0, y0, x3, y3, t);
        }
    }

    // --- places on it ----------------------------------------------------------------------

    /** The first piece that ends at this distance or behind it. */
    private int pieceAt(float distance) {
        int low = 0, high = mPieces - 1;
        while (low < high) {
            final int middle = (low + high) >>> 1;
            if (mEnds[middle] < distance) low = middle + 1; else high = middle;
        }
        return low;
    }

    /** The curve's parameter at a distance that is on this piece. */
    private float paramAt(int piece, float distance) {
        final float start = piece > 0 ? mEnds[piece - 1] : 0;
        final float t = piece > 0 && mCurveOf[piece - 1] == mCurveOf[piece] ? mParams[piece - 1] : 0;
        return t + (mParams[piece] - t) * (distance - start) / (mEnds[piece] - start);
    }

    private void position(int curve, float t, float[] out) {
        for (int axis = 0; axis < 2; axis++) out[axis] = blend(curve, axis, t, t, t);
    }

    /** One coordinate of the curve's blossom: the point at t if all three are t, else the control points of the curve's part between them. */
    private float blend(int curve, int axis, float r, float s, float t) {
        final float[] p = mCurves;
        final int i = curve * CURVE + axis;
        if (mVerbs[curve] == Path.VERB_LINE) return lerp(p[i], p[i + 2], t);
        if (mVerbs[curve] == Path.VERB_QUAD) return lerp(lerp(p[i], p[i + 2], s), lerp(p[i + 2], p[i + 4], s), t);
        final float b = lerp(p[i + 2], p[i + 4], r);
        return lerp(lerp(lerp(p[i], p[i + 2], r), b, s), lerp(b, lerp(p[i + 4], p[i + 6], r), s), t);
    }

    private static float lerp(float a, float b, float t) {
        return t == 1 ? b : a + (b - a) * t;
    }

    private void tangent(int curve, float t, float[] out) {
        final float[] p = mCurves;
        final int i = curve * CURVE;
        final int verb = mVerbs[curve];
        float x, y;
        if (verb == Path.VERB_LINE) {
            x = p[i + 2] - p[i];
            y = p[i + 3] - p[i + 1];
        } else if (verb == Path.VERB_QUAD) {
            x = lerp(p[i + 2] - p[i], p[i + 4] - p[i + 2], t);
            y = lerp(p[i + 3] - p[i + 1], p[i + 5] - p[i + 3], t);
        } else {
            x = lerp(lerp(p[i + 2] - p[i], p[i + 4] - p[i + 2], t), lerp(p[i + 4] - p[i + 2], p[i + 6] - p[i + 4], t), t);
            y = lerp(lerp(p[i + 3] - p[i + 1], p[i + 5] - p[i + 3], t), lerp(p[i + 5] - p[i + 3], p[i + 7] - p[i + 5], t), t);
        }
        if (x == 0 && y == 0 && verb != Path.VERB_LINE && (t == 0 || t == 1)) {
            // A control point lies on the end: the direction is the one to the next point that does not.
            final int end = i + (verb == Path.VERB_QUAD ? 4 : 6);
            final int from = t == 0 ? i : end - 4, to = t == 0 ? i + 4 : end;
            x = p[to] - p[from];
            y = p[to + 1] - p[from + 1];
            if (x == 0 && y == 0) {
                x = p[end] - p[i];
                y = p[end + 1] - p[i + 1];
            }
        }
        final double length = Math.sqrt((double) x * x + (double) y * y);
        out[0] = length > 0 ? (float) (x / length) : 0;
        out[1] = length > 0 ? (float) (y / length) : 0;
    }

    /** Appends the part of a curve between two of its parameters. */
    private void append(Path dst, int curve, float from, float to) {
        if (from == to) {
            dst.rLineTo(0, 0);  // too short for a float: a line without a length, so that there is a contour
        } else if (mVerbs[curve] == Path.VERB_LINE) {
            dst.lineTo(blend(curve, 0, to, to, to), blend(curve, 1, to, to, to));
        } else if (mVerbs[curve] == Path.VERB_QUAD) {
            dst.quadTo(blend(curve, 0, 0, from, to), blend(curve, 1, 0, from, to), blend(curve, 0, to, to, to), blend(curve, 1, to, to, to));
        } else {
            dst.cubicTo(blend(curve, 0, from, from, to), blend(curve, 1, from, from, to), blend(curve, 0, from, to, to), blend(curve, 1, from, to, to),
                    blend(curve, 0, to, to, to), blend(curve, 1, to, to, to));
        }
    }
}
