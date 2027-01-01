package android.graphics;

import java.util.Arrays;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * A geometric path of lines, quadratic and cubic Béziers. Arcs, ovals, circles, conics
 * and round rects are converted to cubic Béziers when added. The renderer
 * receives the op list as-is.
 */
public class Path {
    static final int VERB_MOVE = 0;
    static final int VERB_LINE = 1;
    static final int VERB_QUAD = 2;
    static final int VERB_CUBIC = 3;
    static final int VERB_CLOSE = 4;

    public enum Direction {
        CW, CCW
    }

    public enum FillType {
        WINDING, EVEN_ODD, INVERSE_WINDING, INVERSE_EVEN_ODD
    }

    public enum Op {
        DIFFERENCE, INTERSECT, UNION, XOR, REVERSE_DIFFERENCE
    }

    /** How far a quarter ellipse's control points lie on the way to its corner. */
    private static final float QUARTER = 0.5522847f;
    private static final AtomicInteger sGenerations = new AtomicInteger(1);  // 1: every new path

    float[] mOps = new float[32];
    int mCount;
    private FillType mFillType = FillType.WINDING;
    private float mLastX, mLastY;  // where the next line starts
    private int mMove;             // where in mOps the last contour's first point is
    private boolean mHasMove;      // the last contour is not closed
    private int mGeneration = 1;   // 0: changed since it was asked for

    public Path() {}

    public Path(Path src) {
        if (src != null) set(src);
    }

    /** Leaves the fill type as it is, unlike rewind(). */
    public void reset() {
        mCount = 0;
        mMove = 0;
        mHasMove = false;
        mLastX = mLastY = 0;
        mGeneration = 0;
    }

    public void rewind() {
        reset();
        mFillType = FillType.WINDING;
    }

    public void set(Path src) {
        if (src == this) return;
        mOps = src.mOps.clone();
        mCount = src.mCount;
        mFillType = src.mFillType;
        mLastX = src.mLastX;
        mLastY = src.mLastY;
        mMove = src.mMove;
        mHasMove = src.mHasMove;
        mGeneration = src.mGeneration;
    }

    public PathIterator getPathIterator() {
        return new PathIterator(this);
    }

    public int getGenerationId() {
        if (mGeneration == 0) mGeneration = sGenerations.incrementAndGet();
        return mGeneration;
    }

    public FillType getFillType() {
        return mFillType;
    }

    public void setFillType(FillType ft) {
        if (ft != mFillType) mGeneration = 0;
        mFillType = ft;
    }

    public boolean isInverseFillType() {
        return mFillType == FillType.INVERSE_WINDING || mFillType == FillType.INVERSE_EVEN_ODD;
    }

    public void toggleInverseFillType() {
        mGeneration = 0;
        switch (mFillType) {
            case WINDING: mFillType = FillType.INVERSE_WINDING; break;
            case EVEN_ODD: mFillType = FillType.INVERSE_EVEN_ODD; break;
            case INVERSE_WINDING: mFillType = FillType.WINDING; break;
            default: mFillType = FillType.EVEN_ODD; break;
        }
    }

    public boolean isEmpty() {
        return mCount == 0;
    }

    /** The coordinates that follow a verb. */
    static int coords(int verb) {
        return verb == VERB_CLOSE ? 0 : verb == VERB_QUAD ? 4 : verb == VERB_CUBIC ? 6 : 2;
    }

    /** Whether it is one contour that only turns to one side, and once around at most, going by its control points. */
    public boolean isConvex() {
        int from = -1;
        boolean another = false;
        float farthest = 0, finite = 0;
        for (int i = 0; i < mCount; ) {
            final int verb = (int) mOps[i++], n = coords(verb);
            if (verb == VERB_MOVE) another = from >= 0;
            else if (n > 0 && another) return false;
            else if (n > 0 && from < 0) from = i - 1;  // the first contour with more than a point
            for (int k = 0; k < n; k++) {
                finite *= mOps[i + k];
                farthest = Math.max(farthest, Math.abs(mOps[i + k]));
            }
            i += n;
        }
        if (finite != 0) return false;
        if (from < 0) return true;
        final double rough = farthest * 4e-7;  // what the points' rounding can turn a line by, times its length
        double firstX = 0, firstY = 0, dx = 0, dy = 0;
        int side = 0, back = 0, turnsX = 0, turnsY = 0;
        final float startX = mOps[from - 2], startY = mOps[from - 1];
        float x = startX, y = startY;
        for (int i = from; ; ) {
            double nextX, nextY;
            final boolean end = i >= mCount || mOps[i] == VERB_MOVE;
            final int n = end ? 2 : coords((int) mOps[i++]);
            for (int k = 0; k < n; k += 2) {
                final float toX = end ? startX : mOps[i + k], toY = end ? startY : mOps[i + k + 1];
                nextX = (double) toX - x;
                nextY = (double) toY - y;
                x = toX;
                y = toY;
                for (int last = end ? 2 : 1; last > 0; last--, nextX = firstX, nextY = firstY) {  // at the end also from the last to the first
                    if (Math.abs(nextX) <= rough && Math.abs(nextY) <= rough) continue;
                    if (dx == 0 && dy == 0) {
                        firstX = nextX;
                        firstY = nextY;
                    } else {
                        final double turn = dx * nextY - dy * nextX, along = dx * nextX + dy * nextY;
                        if (Math.abs(turn) > rough * (Math.abs(dx) + Math.abs(dy) + Math.abs(nextX) + Math.abs(nextY))) {
                            if (side != 0 && side > 0 != turn > 0) return false;
                            side = turn > 0 ? 1 : -1;
                        } else if (along < 0 && ++back > 2) {
                            return false;
                        }
                        if (dx * nextX < 0) turnsX++;
                        if (dy * nextY < 0) turnsY++;
                    }
                    dx = nextX;
                    dy = nextY;
                }
            }
            if (end) return (side == 0 || back == 0) && turnsX <= 2 && turnsY <= 2;
            i += n;
        }
    }

    /** Whether it is the outline of one upright rectangle, closed or not. */
    public boolean isRect(RectF rect) {
        float x = 0, y = 0, startX = 0, startY = 0, endX = 0, endY = 0, cornerX = 0, cornerY = 0, acrossX = 0, acrossY = 0;
        int sides = 0, first = -1, second = -1, direction = -1;
        boolean ended = false;
        for (int i = 0; i < mCount; ) {
            final int verb = (int) mOps[i++];
            if (verb == VERB_QUAD || verb == VERB_CUBIC || ended && verb != VERB_MOVE) return false;
            if (verb == VERB_MOVE) {
                ended = sides > 0;  // a point at the end does no harm
                if (!ended) {
                    startX = x = mOps[i];
                    startY = y = mOps[i + 1];
                }
                i += 2;
                continue;
            }
            if (verb == VERB_CLOSE && sides == 0) return false;  // only a point

            final float toX = verb == VERB_LINE ? mOps[i] : startX, toY = verb == VERB_LINE ? mOps[i + 1] : startY;
            if (x != toX && y != toY || (toX + toY) * 0 != 0) return false;  // aslant or not finite
            final int d = toX > x ? 0 : toY > y ? 1 : toX < x ? 2 : toY < y ? 3 : -1;
            if (verb == VERB_LINE) {
                endX = toX;
                endY = toY;
                i += 2;
            } else {
                ended = true;
            }

            if (d < 0 || ended && d == first) continue;  // starting within a side, the last line goes on as the first one
            if (d != direction) {
                direction = d;
                sides++;
                if (sides == 1) {
                    first = d;
                } else if (sides == 2) {
                    second = d;
                    cornerX = x;
                    cornerY = y;
                } else if (sides > 4 || d != ((sides == 3 ? first : second) ^ 2)) {  // not back
                    return false;
                }
            }
            x = toX;
            y = toY;
            if (sides == 3) {
                acrossX = x;
                acrossY = y;
            }
        }
        if (sides < 3 || startX != endX && startY != endY) return false;
        if (rect != null) rect.set(Math.min(cornerX, acrossX), Math.min(cornerY, acrossY), Math.max(cornerX, acrossX), Math.max(cornerY, acrossY));
        return true;
    }

    /** Makes room for a verb and its n coordinates and says where these go. */
    private int push(int verb, int n) {
        final int at = mCount + 1;
        mCount = at + n;
        if (mCount > mOps.length) mOps = Arrays.copyOf(mOps, Math.max(mCount, mOps.length * 2));
        mOps[at - 1] = verb;
        mGeneration = 0;
        return at;
    }

    private void ensureMove() {
        if (!mHasMove) moveTo(mLastX, mLastY);
    }

    /** After changes to the points. */
    private void settle() {
        final int last = mHasMove ? mCount - 2 : mMove;
        mLastX = mCount == 0 ? 0 : mOps[last];
        mLastY = mCount == 0 ? 0 : mOps[last + 1];
        mGeneration = 0;
    }

    public void moveTo(float x, float y) {
        if (!mHasMove || mMove != mCount - 2) mMove = push(VERB_MOVE, 2);  // else instead of the last one
        mOps[mMove] = mLastX = x;
        mOps[mMove + 1] = mLastY = y;
        mHasMove = true;
        mGeneration = 0;
    }

    public void rMoveTo(float dx, float dy) {
        moveTo(mLastX + dx, mLastY + dy);
    }

    public void lineTo(float x, float y) {
        ensureMove();
        final int i = push(VERB_LINE, 2);
        mOps[i] = mLastX = x;
        mOps[i + 1] = mLastY = y;
    }

    public void rLineTo(float dx, float dy) {
        lineTo(mLastX + dx, mLastY + dy);
    }

    public void quadTo(float x1, float y1, float x2, float y2) {
        ensureMove();
        final int i = push(VERB_QUAD, 4);
        mOps[i] = x1;
        mOps[i + 1] = y1;
        mOps[i + 2] = mLastX = x2;
        mOps[i + 3] = mLastY = y2;
    }

    public void rQuadTo(float dx1, float dy1, float dx2, float dy2) {
        quadTo(mLastX + dx1, mLastY + dy1, mLastX + dx2, mLastY + dy2);
    }

    /** An ellipse's part for a weight below 1, a hyperbola's above; drawn as cubics, like arcs. */
    public void conicTo(float x1, float y1, float x2, float y2, float weight) {
        if (!(weight > 0)) {
            lineTo(x2, y2);
        } else if (weight == Float.POSITIVE_INFINITY) {
            lineTo(x1, y1);
            lineTo(x2, y2);
        } else if (weight == 1) {
            quadTo(x1, y1, x2, y2);
        } else {
            ensureMove();
            conic(mLastX, mLastY, x1, y1, x2, y2, weight);
        }
    }

    public void rConicTo(float dx1, float dy1, float dx2, float dy2, float weight) {
        conicTo(mLastX + dx1, mLastY + dy1, mLastX + dx2, mLastY + dy2, weight);
    }

    private void conic(double x0, double y0, double x1, double y1, double x2, double y2, double w) {
        if (w > 0.7 && w < 1.2) {  // a quarter ellipse at most
            final double k = 4 * w / (3 * (1 + w));
            cubicTo((float) (x0 + k * (x1 - x0)), (float) (y0 + k * (y1 - y0)), (float) (x2 + k * (x1 - x2)), (float) (y2 + k * (y1 - y2)), (float) x2, (float) y2);
            return;
        }
        final double by = 1 / (1 + w), ax = (x0 + w * x1) * by, ay = (y0 + w * y1) * by, bx = (x2 + w * x1) * by, by2 = (y2 + w * y1) * by;
        final double half = Math.sqrt((1 + w) / 2), x = (ax + bx) / 2, y = (ay + by2) / 2;
        conic(x0, y0, ax, ay, x, y, half);
        conic(x, y, bx, by2, x2, y2, half);
    }

    public void cubicTo(float x1, float y1, float x2, float y2, float x3, float y3) {
        ensureMove();
        final int i = push(VERB_CUBIC, 6);
        mOps[i] = x1;
        mOps[i + 1] = y1;
        mOps[i + 2] = x2;
        mOps[i + 3] = y2;
        mOps[i + 4] = mLastX = x3;
        mOps[i + 5] = mLastY = y3;
    }

    public void rCubicTo(float x1, float y1, float x2, float y2, float x3, float y3) {
        cubicTo(mLastX + x1, mLastY + y1, mLastX + x2, mLastY + y2, mLastX + x3, mLastY + y3);
    }

    public void close() {
        if (!mHasMove) return;  // it is, or there is nothing
        push(VERB_CLOSE, 0);
        mHasMove = false;
        settle();
    }

    public void setLastPoint(float dx, float dy) {
        if (mCount == 0) {
            moveTo(dx, dy);
            return;
        }
        final int last = mHasMove ? mCount - 2 : mCount - 3;  // before the close
        mOps[last] = dx;
        mOps[last + 1] = dy;
        settle();
    }

    // --- arcs and shapes ------------------------------------------------------

    /** Appends an elliptical arc as cubics. Whole turns do not count: 360 degrees are only a point, on Android as well. */
    private void arc(RectF oval, float startAngle, float sweepAngle, boolean forceMoveTo) {
        if (oval.right < oval.left || oval.bottom < oval.top) return;
        final double cx = ((double) oval.left + oval.right) / 2, cy = ((double) oval.top + oval.bottom) / 2;
        final double rx = ((double) oval.right - oval.left) / 2, ry = ((double) oval.bottom - oval.top) / 2;
        double a = Math.toRadians(startAngle % 360);
        final float x = (float) (cx + rx * Math.cos(a)), y = (float) (cy + ry * Math.sin(a));
        if (forceMoveTo || mCount == 0) moveTo(x, y);
        else if (!(Math.abs(x - mLastX) <= 1f / 4096 && Math.abs(y - mLastY) <= 1f / 4096)) lineTo(x, y);
        final float sweep = sweepAngle % 360;
        if (sweep == 0 || rx == 0 && ry == 0) return;
        double cosA = Math.cos(a), sinA = Math.sin(a);
        for (float left = Math.abs(sweep); left > 0; left -= 90) {  // quarters and a rest, so that the points stay within the oval's bounds
            final double step = Math.copySign(Math.toRadians(Math.min(left, 90)), sweep), k = 4.0 / 3.0 * Math.tan(step / 4);
            a += step;
            final double cosB = Math.cos(a), sinB = Math.sin(a);
            cubicTo((float) (cx + rx * (cosA - k * sinA)), (float) (cy + ry * (sinA + k * cosA)),
                    (float) (cx + rx * (cosB + k * sinB)), (float) (cy + ry * (sinB - k * cosB)),
                    (float) (cx + rx * cosB), (float) (cy + ry * sinB));
            cosA = cosB;
            sinA = sinB;
        }
    }

    /** A quarter ellipse from the last point to x, y; its corner is cx, cy. */
    private void quarter(float cx, float cy, float x, float y) {
        cubicTo(mLastX + QUARTER * (cx - mLastX), mLastY + QUARTER * (cy - mLastY), x + QUARTER * (cx - x), y + QUARTER * (cy - y), x, y);
    }

    public void arcTo(RectF oval, float startAngle, float sweepAngle, boolean forceMoveTo) {
        arc(oval, startAngle, sweepAngle, forceMoveTo);
    }

    public void arcTo(RectF oval, float startAngle, float sweepAngle) {
        arcTo(oval, startAngle, sweepAngle, false);
    }

    public void arcTo(float left, float top, float right, float bottom, float startAngle, float sweepAngle,
            boolean forceMoveTo) {
        arcTo(new RectF(left, top, right, bottom), startAngle, sweepAngle, forceMoveTo);
    }

    public void addArc(RectF oval, float startAngle, float sweepAngle) {
        if (!(oval.left < oval.right && oval.top < oval.bottom) || sweepAngle == 0) return;
        final float side = startAngle / 90;
        if (Math.abs(sweepAngle) >= 360 && Math.abs(side - Math.round(side)) <= 1f / 4096) {
            oval(oval.left, oval.top, oval.right, oval.bottom, sweepAngle > 0 ? Direction.CW : Direction.CCW, Math.round(side) & 3);
        } else {
            arc(oval, startAngle, sweepAngle, true);
        }
    }

    public void addArc(float left, float top, float right, float bottom, float startAngle, float sweepAngle) {
        addArc(new RectF(left, top, right, bottom), startAngle, sweepAngle);
    }

    public void addRect(RectF rect, Direction dir) {
        addRect(rect.left, rect.top, rect.right, rect.bottom, dir);
    }

    public void addRect(float left, float top, float right, float bottom, Direction dir) {
        moveTo(left, top);
        if (dir == Direction.CCW) {
            lineTo(left, bottom);
            lineTo(right, bottom);
            lineTo(right, top);
        } else {
            lineTo(right, top);
            lineTo(right, bottom);
            lineTo(left, bottom);
        }
        close();
    }

    public void addOval(RectF oval, Direction dir) {
        addOval(oval.left, oval.top, oval.right, oval.bottom, dir);
    }

    public void addOval(float left, float top, float right, float bottom, Direction dir) {
        oval(left, top, right, bottom, dir, 0);
    }

    /** From one of its four outermost points: 0 is the right one, 1 the lowest. */
    private void oval(float left, float top, float right, float bottom, Direction dir, int from) {
        final float cx = left * 0.5f + right * 0.5f, cy = top * 0.5f + bottom * 0.5f;
        moveTo(from == 0 ? right : from == 2 ? left : cx, from == 1 ? bottom : from == 3 ? top : cy);
        for (int i = 0, at = from; i < 4; i++) {
            final int to = at + (dir == Direction.CCW ? 3 : 1) & 3;
            quarter(at == 0 || to == 0 ? right : left, at == 1 || to == 1 ? bottom : top,
                    to == 0 ? right : to == 2 ? left : cx, to == 1 ? bottom : to == 3 ? top : cy);
            at = to;
        }
        close();
    }

    public void addCircle(float x, float y, float radius, Direction dir) {
        if (radius > 0) addOval(x - radius, y - radius, x + radius, y + radius, dir);
    }

    public void addRoundRect(RectF rect, float rx, float ry, Direction dir) {
        addRoundRect(rect.left, rect.top, rect.right, rect.bottom, rx, ry, dir);
    }

    public void addRoundRect(float left, float top, float right, float bottom, float rx, float ry, Direction dir) {
        if (rx < 0 || ry < 0) return;
        addRoundRect(left, top, right, bottom, new float[] {rx, ry, rx, ry, rx, ry, rx, ry}, dir);
    }

    public void addRoundRect(RectF rect, float[] radii, Direction dir) {
        addRoundRect(rect.left, rect.top, rect.right, rect.bottom, radii, dir);
    }

    /** radii: {tlx, tly, trx, try, brx, bry, blx, bly}. Starts at the left side: clockwise at its lower end, else at the upper one. */
    public void addRoundRect(float left, float top, float right, float bottom, float[] radii, Direction dir) {
        if (radii.length < 8) throw new ArrayIndexOutOfBoundsException("radii[] needs 8 values");
        final float l = Math.min(left, right), t = Math.min(top, bottom), r = Math.max(left, right), b = Math.max(top, bottom);
        final double w = (double) r - l, h = (double) b - t;
        final float[] a = new float[8];
        boolean round = false;
        for (int i = 0; i < 8; i += 2) {
            if (!(radii[i] > 0 && radii[i + 1] > 0)) continue;  // a corner without one of them has none
            a[i] = radii[i];
            a[i + 1] = radii[i + 1];
            round = true;
        }
        float finite = 0;
        for (int i = 0; i < 8; i++) finite *= radii[i];
        if (!round || finite != 0 || !(w > 0 && h > 0)) {
            if (dir == Direction.CCW) {
                addRect(l, t, r, b, dir);
            } else {
                polygon(l, b, l, t, r, t, r, b);
            }
            return;
        }

        double scale = Math.min(Math.min(1, w / ((double) a[0] + a[2])), w / ((double) a[4] + a[6]));  // x / 0 is infinite

        scale = Math.min(Math.min(scale, h / ((double) a[1] + a[7])), h / ((double) a[3] + a[5]));
        if (scale < 1) {
            for (int i = 0; i < 8; i++) a[i] = (float) (a[i] * scale);
        }
        if (Math.min(Math.min(a[0], a[2]), Math.min(a[4], a[6])) >= (float) w / 2 && Math.min(Math.min(a[1], a[3]), Math.min(a[5], a[7])) >= (float) h / 2) {
            oval(l, t, r, b, dir, 2);
            return;
        }
        if (dir == Direction.CCW) {
            moveTo(l, t + a[1]);
            lineTo(l, b - a[7]);
            if (a[6] > 0) quarter(l, b, l + a[6], b);
            lineTo(r - a[4], b);
            if (a[4] > 0) quarter(r, b, r, b - a[5]);
            lineTo(r, t + a[3]);
            if (a[2] > 0) quarter(r, t, r - a[2], t);
            lineTo(l + a[0], t);
            if (a[0] > 0) quarter(l, t, l, t + a[1]);
        } else {
            moveTo(l, b - a[7]);
            lineTo(l, t + a[1]);
            if (a[0] > 0) quarter(l, t, l + a[0], t);
            lineTo(r - a[2], t);
            if (a[2] > 0) quarter(r, t, r, t + a[3]);
            lineTo(r, b - a[5]);
            if (a[4] > 0) quarter(r, b, r - a[4], b);
            lineTo(l + a[6], b);
            if (a[6] > 0) quarter(l, b, l, b - a[7]);
        }
        close();
    }

    private void polygon(float... points) {
        moveTo(points[0], points[1]);
        for (int i = 2; i < points.length; i += 2) lineTo(points[i], points[i + 1]);
        close();
    }

    public void addPath(Path src) {
        addPath(src, null);
    }

    public void addPath(Path src, float dx, float dy) {
        Matrix m = new Matrix();
        m.setTranslate(dx, dy);
        addPath(src, m);
    }

    public void addPath(Path src, Matrix matrix) {
        final int n = src.mCount;
        if (n == 0) return;
        final int base = mCount == 3 && (matrix == null || matrix.isIdentity()) ? 0 : mCount;  // instead of a point alone


        if (base + n > mOps.length) mOps = Arrays.copyOf(mOps, Math.max(base + n, mOps.length * 2));
        System.arraycopy(src.mOps, 0, mOps, base, n);
        mCount = base + n;
        mMove = base + src.mMove;
        mHasMove = src.mHasMove;
        map(base, matrix);
    }

    /** Moves the points from there on. */
    private void map(int from, Matrix matrix) {
        for (int i = from; matrix != null && i < mCount; ) {
            final int n = coords((int) mOps[i++]);
            if (n > 0) matrix.mapPoints(mOps, i, mOps, i, n / 2);
            i += n;
        }
        settle();
    }

    public void offset(float dx, float dy) {
        Matrix m = new Matrix();
        m.setTranslate(dx, dy);
        transform(m);
    }

    public void offset(float dx, float dy, Path dst) {
        if (dst != null) {
            dst.set(this);
            dst.offset(dx, dy);
        } else {
            offset(dx, dy);
        }
    }

    public void transform(Matrix matrix, Path dst) {
        final Path to = dst != null ? dst : this;
        to.set(this);
        to.map(0, matrix);
    }

    public void transform(Matrix matrix) {
        transform(matrix, null);
    }

    public boolean op(Path path, Op op) {
        return op(this, path, op);
    }

    public boolean op(Path path1, Path path2, Op op) {
        return PathOps.op(path1, path2, op, this);
    }

    /** Of all points, control points too, whatever exact says. */
    public void computeBounds(RectF bounds, boolean exact) {
        float l = Float.MAX_VALUE, t = Float.MAX_VALUE, r = -Float.MAX_VALUE, b = -Float.MAX_VALUE, finite = 0;
        for (int i = 0; i < mCount; ) {
            for (int n = coords((int) mOps[i++]); n > 0; n -= 2, i += 2) {
                final float x = mOps[i], y = mOps[i + 1];
                finite = finite * x * y;
                l = Math.min(l, x);
                t = Math.min(t, y);
                r = Math.max(r, x);
                b = Math.max(b, y);
            }
        }
        if (mCount == 0 || finite != 0) bounds.set(0, 0, 0, 0);
        else bounds.set(l, t, r, b);
    }

    public void computeBounds(RectF bounds) {
        computeBounds(bounds, true);
    }

    /** Points on it, close enough for lines between them: how far along the whole length each lies, x and y. */
    public float[] approximate(float acceptableError) {
        if (acceptableError < 0) throw new IllegalArgumentException("acceptableError must be greater than or equal to 0");
        final Flat flat = new Flat((double) acceptableError * acceptableError);
        float x = 0, y = 0, startX = 0, startY = 0;
        for (int i = 0; i < mCount; ) {
            final int verb = (int) mOps[i++], n = coords(verb);
            if (verb == VERB_MOVE) {
                if (i + n == mCount) break;  // it starts nothing
                startX = mOps[i];
                startY = mOps[i + 1];
                flat.add(startX, startY, 0);
            } else if (verb == VERB_CLOSE) {
                flat.line(startX, startY);
            } else if (verb == VERB_LINE) {
                flat.line(mOps[i], mOps[i + 1]);
            } else {
                flat.curve(mOps, i, verb, x, y);
            }
            x = n > 0 ? mOps[i + n - 2] : startX;
            y = n > 0 ? mOps[i + n - 1] : startY;
            i += n;
        }
        if (flat.count == 0) flat.add(mCount == 3 ? mOps[1] : 0, mCount == 3 ? mOps[2] : 0, 0);
        if (flat.length == 0) {
            flat.add(flat.lastX, flat.lastY, 1);
            flat.length = 1;
        }
        final float[] points = Arrays.copyOf(flat.points, flat.count);
        for (int i = 0; i < points.length; i += 3) points[i] = (float) (points[i] / flat.length);
        return points;
    }

    private static final class Flat {
        private static final int HALVES = 12;  // of a curve
        final double error;                    // squared
        float[] points = new float[96];
        int count;
        double length;
        float lastX, lastY;
        double x0, y0, x1, y1, x2, y2, x3, y3;
        int verb;

        Flat(double error) {
            this.error = error;
        }

        void add(float x, float y, double by) {
            if (count == points.length) points = Arrays.copyOf(points, count * 2);
            length += by;
            points[count++] = (float) length;
            points[count++] = lastX = x;
            points[count++] = lastY = y;
        }

        void line(float x, float y) {
            if (x != lastX || y != lastY) add(x, y, Math.hypot((double) x - lastX, (double) y - lastY));
        }

        void curve(float[] p, int i, int verb, float x, float y) {
            this.verb = verb;
            x0 = x;
            y0 = y;
            x1 = p[i];
            y1 = p[i + 1];
            x2 = p[i + 2];
            y2 = p[i + 3];
            if (verb == VERB_CUBIC) {
                x3 = p[i + 4];
                y3 = p[i + 5];
            }
            final float endX = verb == VERB_CUBIC ? p[i + 4] : p[i + 2], endY = verb == VERB_CUBIC ? p[i + 5] : p[i + 3];
            part(0, x, y, 1, endX, endY, HALVES);
            line(endX, endY);
        }

        private double at(double t, double a, double b, double c, double d) {
            final double u = 1 - t;
            return verb == VERB_QUAD ? u * u * a + 2 * u * t * b + t * t * c : u * u * u * a + 3 * u * t * (u * b + t * c) + t * t * t * d;
        }

        private boolean off(double x, double y, double fromX, double fromY, double toX, double toY) {
            final double dx = x - (fromX + toX) / 2, dy = y - (fromY + toY) / 2;
            return dx * dx + dy * dy > error;
        }

        private void part(double from, double fromX, double fromY, double to, double toX, double toY, int halves) {
            final double half = (from + to) / 2, x = at(half, x0, x1, x2, x3), y = at(half, y0, y1, y2, y3);
            if (halves == 0) return;
            if (!off(x, y, fromX, fromY, toX, toY)) {
                if (verb == VERB_QUAD) return;
                final double quarter = (from + half) / 2;  // an S crosses its line in the middle
                if (!off(at(quarter, x0, x1, x2, x3), at(quarter, y0, y1, y2, y3), fromX, fromY, x, y)) return;
            }
            part(from, fromX, fromY, half, x, y, halves - 1);
            line((float) x, (float) y);
            part(half, x, y, to, toX, toY, halves - 1);
        }
    }

    /** Whether both have the same verbs. */
    public boolean isInterpolatable(Path otherPath) {
        if (mCount != otherPath.mCount) return false;
        for (int i = 0; i < mCount; i += 1 + coords((int) mOps[i])) {
            if (mOps[i] != otherPath.mOps[i]) return false;
        }
        return true;
    }

    /** With t = 1 the result is this path and with 0 the other one: so it is on Android, though the documentation has it the other way round. */
    public boolean interpolate(Path otherPath, float t, Path interpolatedPath) {
        if (!isInterpolatable(otherPath)) return false;
        final Path made = new Path(this);
        for (int i = 0; i < mCount; ) {
            for (int n = coords((int) mOps[i++]); n > 0; n--, i++) made.mOps[i] = mOps[i] * t + otherPath.mOps[i] * (1 - t);
        }
        made.settle();
        interpolatedPath.set(made);
        return true;
    }

    public void incReserve(int extraPtCount) {}
}
