package android.graphics;

import java.util.Arrays;

/**
 * Path.op: what two filled paths cover together, in common, and so on.
 *
 * Lines and curves are cut where they turn, so that each piece only goes down and to one side; pieces that go on where another ends are a
 * chain. The heights at which a chain starts, ends or crosses another one ("levels") divide the picture into bands. Within a band no two
 * chains cross: going through them from left to right says where the result's inside starts and ends. Such an edge runs down through the
 * bands as long as it is one; where edges end and others begin, the ends at that level are joined in pairs from left to right. So every
 * contour is closed, however inexact a crossing is. What comes out are parts of the lines and curves that went in.
 */
final class PathOps {
    /** A line's or curve's part that only goes down and to one side. */
    private static final class Piece {
        int curve;
        double top, bottom, left, right;
        double topT, bottomT;
        double[] ys, xs, ts;  // points on it from top to bottom, close enough together for straight lines between them
        int at;               // which of these lines was asked for last
        Piece above, below;   // in its chain
        int[] crossLevels = NONE;
        double[] crossYs, crossTs;
        int crossings;
    }

    private static final class Chain {
        boolean second;       // of the second path
        int turn;             // 1 if its path goes down here, -1 if up
        Piece top, bottom;
        Piece at;             // where the sweep is
        int first, last;      // levels
        double x;             // at the height that is looked at
        boolean exact;
        boolean same;         // lies on the one before it
        int run = -1;         // the edge of the result that it is at the moment
        int state;
    }

    private static final int[] NONE = new int[0];

    // The curves: x and y as polynomials of t, from t * t * t down; and their points as they came in.
    private double[] mX = new double[64], mY = new double[64];
    private float[] mPoints = new float[128];
    private int[] mVerbs = new int[16];
    private int mCurves;
    private Piece[] mPieces = new Piece[32];
    private int mCount;
    private Chain[] mChains = new Chain[16];
    private int mChainCount;
    private Piece mLast;    // the piece read last, if the next one can go on there, and its chain's turn
    private int mLastTurn;
    private double mFine;   // how far a piece may be from the lines between its points
    private double mSame;   // below this, two places are one
    private double[] mLevels = new double[64];
    private int mLevelCount;

    // The result's edges: a chain between two places. Of each end (2 * edge + 0 top, 1 bottom) the place, and the end it is joined to.
    private Piece[] mEndPiece = new Piece[64];
    private double[] mRunT = new double[64], mRunX = new double[64], mRunY = new double[64];
    private int[] mJoined = new int[64];
    private int mRuns;

    private PathOps() {}

    /** Whether it worked; if not, out is as before. */
    static boolean op(Path one, Path two, Path.Op op, Path out) {
        float finite = 0;
        for (Path p : new Path[] {one, two}) {
            for (int i = 0; i < p.mCount; i++) finite *= p.mOps[i];
        }
        if (finite != 0) return false;  // NaN: a point is not finite
        final PathOps o = new PathOps();
        final RectF a = new RectF(), b = new RectF();
        one.computeBounds(a, true);
        two.computeBounds(b, true);
        final double size = Math.max(Math.max((double) a.right - a.left, (double) a.bottom - a.top), Math.max((double) b.right - b.left, (double) b.bottom - b.top));
        double far = 1e-30;
        for (RectF r : new RectF[] {a, b}) far = Math.max(far, Math.max(Math.max(Math.abs(r.left), Math.abs(r.top)), Math.max(Math.abs(r.right), Math.abs(r.bottom))));
        o.mSame = far * 5e-7;  // about what the points' floats leave open
        o.mFine = Math.max(size * 1e-4, o.mSame / 4);
        o.read(one, false);
        o.read(two, true);
        o.cross();
        o.levels();
        final boolean outside = result(op, one.isInverseFillType(), two.isInverseFillType());
        o.sweep(one, two, op, outside);
        final Path made = new Path();
        o.write(made);
        made.setFillType(outside ? Path.FillType.INVERSE_EVEN_ODD : Path.FillType.EVEN_ODD);
        out.set(made);
        return true;
    }

    private static boolean result(Path.Op op, boolean a, boolean b) {
        switch (op) {
            case DIFFERENCE: return a && !b;
            case INTERSECT: return a && b;
            case UNION: return a || b;
            case XOR: return a != b;
            default: return b && !a;
        }
    }

    // --- the paths' pieces ------------------------------------------------------------------

    private void read(Path p, boolean second) {
        final float[] ops = p.mOps;
        float x = 0, y = 0, startX = 0, startY = 0;
        for (int i = 0; i < p.mCount; ) {
            final int verb = (int) ops[i++];
            if (verb == Path.VERB_MOVE || verb == Path.VERB_CLOSE) {
                add(Path.VERB_LINE, second, x, y, startX, startY, 0, 0, 0, 0);  // what is filled is closed
                mLast = null;
                if (verb == Path.VERB_MOVE) {
                    startX = ops[i++];
                    startY = ops[i++];
                }
                x = startX;
                y = startY;
            } else {
                final int n = verb == Path.VERB_LINE ? 2 : verb == Path.VERB_QUAD ? 4 : 6;
                add(verb, second, x, y, ops[i], ops[i + 1], n > 2 ? ops[i + 2] : 0, n > 2 ? ops[i + 3] : 0, n > 4 ? ops[i + 4] : 0, n > 4 ? ops[i + 5] : 0);
                x = ops[i + n - 2];
                y = ops[i + n - 1];
                i += n;
            }
        }
        add(Path.VERB_LINE, second, x, y, startX, startY, 0, 0, 0, 0);
        mLast = null;
    }

    private void add(int verb, boolean second, float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3) {
        if (verb == Path.VERB_LINE && y0 == y1) {  // level lines come by themselves, where edges are joined
            if (x0 != x1) mLast = null;
            return;
        }
        final int c = mCurves++;
        if (c == mVerbs.length) {
            mVerbs = Arrays.copyOf(mVerbs, c * 2);
            mX = Arrays.copyOf(mX, c * 8);
            mY = Arrays.copyOf(mY, c * 8);
            mPoints = Arrays.copyOf(mPoints, c * 16);
        }
        mVerbs[c] = verb;
        final float[] p = mPoints;
        int i = c * 8;
        p[i++] = x0; p[i++] = y0; p[i++] = x1; p[i++] = y1; p[i++] = x2; p[i++] = y2; p[i++] = x3; p[i] = y3;
        polynomial(mX, c, verb, x0, x1, x2, x3);
        polynomial(mY, c, verb, y0, y1, y2, y3);
        // Cut where x or y turns.
        final double[] cuts = new double[6];
        int n = 1;
        if (verb != Path.VERB_LINE) {
            n = turns(mX, c, cuts, n);
            n = turns(mY, c, cuts, n);
            Arrays.sort(cuts, 1, n);
        }
        cuts[n] = 1;
        for (int k = 0; k < n; k++) piece(c, second, cuts[k], cuts[k + 1]);
    }

    private static void polynomial(double[] to, int c, int verb, double p0, double p1, double p2, double p3) {
        final int i = c * 4;
        if (verb == Path.VERB_LINE) {
            to[i] = to[i + 1] = 0;
            to[i + 2] = p1 - p0;
        } else if (verb == Path.VERB_QUAD) {
            to[i] = 0;
            to[i + 1] = p0 - 2 * p1 + p2;
            to[i + 2] = 2 * (p1 - p0);
        } else {
            to[i] = p3 - p0 + 3 * (p1 - p2);
            to[i + 1] = 3 * (p0 - 2 * p1 + p2);
            to[i + 2] = 3 * (p1 - p0);
        }
        to[i + 3] = p0;
    }

    private static double value(double[] of, int c, double t) {
        final int i = c * 4;
        return ((of[i] * t + of[i + 1]) * t + of[i + 2]) * t + of[i + 3];
    }

    private static double slope(double[] of, int c, double t) {
        final int i = c * 4;
        return (3 * of[i] * t + 2 * of[i + 1]) * t + of[i + 2];
    }

    private static int turns(double[] of, int c, double[] cuts, int n) {
        final double a = 3 * of[c * 4], b = 2 * of[c * 4 + 1], d = of[c * 4 + 2];
        final double root = b * b - 4 * a * d;
        if (!(root > 0)) return n;
        final double q = -(b + Math.copySign(Math.sqrt(root), b)) / 2;
        final double t = d / q, s = q / a;
        if (t > 1e-9 && t < 1 - 1e-9) cuts[n++] = t;
        if (a != 0 && s > 1e-9 && s < 1 - 1e-9) cuts[n++] = s;
        return n;
    }

    private void piece(int c, boolean second, double from, double to) {
        final double y0 = value(mY, c, from), y1 = value(mY, c, to);
        if (!(from < to)) return;
        if (y0 == y1) {
            mLast = null;
            return;
        }
        final Piece p = new Piece();
        final boolean down = y0 < y1;
        p.curve = c;
        p.topT = down ? from : to;
        p.bottomT = down ? to : from;
        int n = 1;
        if (mVerbs[c] != Path.VERB_LINE) {
            // The largest bend of the part says how many straight lines are close enough to it.
            final int i = c * 4;
            final double bendX = Math.max(Math.abs(6 * mX[i] * from + 2 * mX[i + 1]), Math.abs(6 * mX[i] * to + 2 * mX[i + 1]));
            final double bendY = Math.max(Math.abs(6 * mY[i] * from + 2 * mY[i + 1]), Math.abs(6 * mY[i] * to + 2 * mY[i + 1]));
            n = (int) Math.max(1, Math.min(200, Math.ceil((to - from) * Math.sqrt((bendX + bendY) / (8 * mFine)))));
        }
        p.ys = new double[n + 1];
        p.xs = new double[n + 1];
        p.ts = new double[n + 1];
        for (int k = 0; k <= n; k++) {
            final double t = k == 0 ? p.topT : k == n ? p.bottomT : p.topT + (p.bottomT - p.topT) * k / n;
            p.ts[k] = t;
            p.xs[k] = value(mX, c, t);
            p.ys[k] = k == 0 ? value(mY, c, t) : Math.max(p.ys[k - 1], value(mY, c, t));
        }
        p.top = p.ys[0];
        p.bottom = p.ys[n];
        p.left = Math.min(p.xs[0], p.xs[n]);
        p.right = Math.max(p.xs[0], p.xs[n]);
        if (mCount == mPieces.length) mPieces = Arrays.copyOf(mPieces, mCount * 2);
        mPieces[mCount++] = p;
        final int turn = down ? 1 : -1;
        if (mLast != null && mLastTurn == turn) {
            final Chain chain = mChains[mChainCount - 1];
            if (down) {
                chain.bottom = mLast.below = p;
                p.above = mLast;
            } else {
                chain.top = mLast.above = p;
                p.below = mLast;
            }
        } else {
            final Chain chain = new Chain();
            chain.top = chain.bottom = p;
            chain.second = second;
            chain.turn = turn;
            if (mChainCount == mChains.length) mChains = Arrays.copyOf(mChains, mChainCount * 2);
            mChains[mChainCount++] = chain;
        }
        mLast = p;
        mLastTurn = turn;
    }

    /** The line between a piece's points that is at this height. */
    private static int find(Piece p, double y) {
        final double[] ys = p.ys;
        int low = p.at, high = ys.length - 2;
        if (ys[low] <= y) {
            if (low == high || y <= ys[low + 1]) return low;  // still the one from before
            if (y <= ys[++low + 1]) return p.at = low;
        } else {
            high = low;
            low = 0;
        }
        while (low < high) {
            final int middle = (low + high) >>> 1;
            if (ys[middle + 1] < y) low = middle + 1; else high = middle;
        }
        return p.at = low;
    }

    private static double part(Piece p, int k, double y) {
        final double height = p.ys[k + 1] - p.ys[k];
        return height > 0 ? Math.max(0, Math.min(1, (y - p.ys[k]) / height)) : 0;
    }

    private static double about(Piece p, double y) {
        final int k = find(p, y);
        return p.xs[k] + (p.xs[k + 1] - p.xs[k]) * part(p, k, y);
    }

    /** The curve's parameter at this height. */
    private double paramAt(Piece p, double y) {
        if (y <= p.top) return p.topT;
        if (y >= p.bottom) return p.bottomT;
        final int k = find(p, y);
        double t = p.ts[k] + (p.ts[k + 1] - p.ts[k]) * part(p, k, y);
        if (p.ys.length == 2 && mVerbs[p.curve] == Path.VERB_LINE) return t;
        double above = p.ts[k], below = p.ts[k + 1];
        for (int i = 0; i < 40; i++) {
            final double miss = value(mY, p.curve, t) - y;
            if (Math.abs(miss) <= mSame * 1e-6) break;
            if (miss < 0) above = t; else below = t;
            double next = t - miss / slope(mY, p.curve, t);
            if (!((next - above) * (next - below) < 0)) next = (above + below) / 2;
            if (next == t) break;
            t = next;
        }
        return t;
    }

    private double exact(Piece p, double y) {
        return value(mX, p.curve, paramAt(p, y));
    }

    /** The piece of a chain that is at this height. */
    private static Piece at(Chain c, double y) {
        Piece p = c.at != null ? c.at : c.top;
        while (y < p.top && p.above != null) p = p.above;
        while (y > p.bottom && p.below != null) p = p.below;
        return c.at = p;
    }

    private static double about(Chain c, double y) {
        return about(at(c, y), y);
    }

    private double exact(Chain c, double y) {
        return exact(at(c, y), y);
    }

    // --- where they cross --------------------------------------------------------------------

    private void cross() {
        Arrays.sort(mPieces, 0, mCount, (a, b) -> Double.compare(a.top, b.top));
        final Piece[] active = new Piece[mCount];
        int n = 0;
        for (int i = 0; i < mCount; i++) {
            final Piece p = mPieces[i];
            int kept = 0;
            for (int k = 0; k < n; k++) {
                final Piece q = active[k];
                if (q.bottom <= p.top) continue;
                active[kept++] = q;
                if (q.left <= p.right + mSame && p.left <= q.right + mSame) cross(p, q);
            }
            n = kept;
            active[n++] = p;
        }
    }

    /** Both as functions of the height: their distance changes its sign where they cross. */
    private void cross(Piece p, Piece q) {
        final double top = Math.max(p.top, q.top), bottom = Math.min(p.bottom, q.bottom);
        if (p.curve == q.curve && (p.topT == q.topT || p.bottomT == q.bottomT)) return;  // two sides of a turn
        if (corner(p, q, true)) {
            if (p.above != null && q.above != null) level(p.top);  // both go through this point: perhaps to the other side
            return;
        }
        if (corner(p, q, false)) {
            if (p.below != null && q.below != null) level(p.bottom);
            return;
        }
        mSide = 0;
        mSideY = mSeenY = Double.NaN;
        cross(p, q, top, bottom, find(p, top), find(p, bottom), find(q, top), find(q, bottom), about(p, top), about(p, bottom), about(q, top), about(q, bottom));
    }

    /** Whether two start (or end) in one point and go apart from there: a line through it has one on each side. */
    private boolean corner(Piece p, Piece q, boolean top) {
        final double pt = top ? p.topT : p.bottomT, qt = top ? q.topT : q.bottomT, x = coordinate(p.curve, 0, pt), y = coordinate(p.curve, 1, pt);
        if (x != coordinate(q.curve, 0, qt) || y != coordinate(q.curve, 1, qt)) return false;
        final double pe = top ? p.bottomT : p.topT, qe = top ? q.bottomT : q.topT, down = top ? 1 : -1;
        final int pn = mVerbs[p.curve], qn = mVerbs[q.curve];
        int side = 0;
        for (int i = 1; i <= pn; i++) {
            final double px = control(p.curve, 0, pt, pe, i) - x, py = (control(p.curve, 1, pt, pe, i) - y) * down;
            for (int k = 1; k <= qn; k++) {
                final double qx = control(q.curve, 0, qt, qe, k) - x, qy = (control(q.curve, 1, qt, qe, k) - y) * down;
                final double turn = px * qy - qx * py;
                final int now = turn > 0 ? 1 : turn < 0 ? -1 : 0;
                if (py < 0 || qy < 0 || now == 0 || side != 0 && now != side) return false;
                side = now;
            }
        }
        return true;
    }

    /** The control point with this number of a curve's part between two parameters. */
    private double control(int c, int axis, double from, double to, int number) {
        final int verb = mVerbs[c];
        if (number == verb) return coordinate(c, axis, to);
        return verb == Path.VERB_QUAD ? blend(c, axis, from, to, to) : number == 1 ? blend(c, axis, from, from, to) : blend(c, axis, from, to, to);
    }

    private int mSide;       // on which side of the other the first one was last: 1 right, -1 left
    private double mSideY;   // and down to which height
    private double mSeenY, mSeen;

    /** Between two heights, where p has the lines pk to pl and goes from pa to pb, and q the same. */
    private void cross(Piece p, Piece q, double top, double bottom, int pk, int pl, int qk, int ql, double pa, double pb, double qa, double qb) {
        // Neither turns back, so what lies between their ends' positions says most.
        final double apart = 3 * mFine;
        if (Math.min(pa, pb) - Math.max(qa, qb) > apart) {
            side(p, q, 1, top, bottom);
        } else if (Math.min(qa, qb) - Math.max(pa, pb) > apart) {
            side(p, q, -1, top, bottom);
        } else if (pk == pl && qk == ql) {
            straight(p, q, top, bottom, pa - qa, pb - qb);
        } else {
            final double y;
            if (pl - pk >= ql - qk) y = p.ys[(pk + pl + 1) / 2]; else y = q.ys[(qk + ql + 1) / 2];
            if (!(y > top && y < bottom)) {  // points at one height
                straight(p, q, top, bottom, pa - qa, pb - qb);
                return;
            }
            final int pm = find(p, y), qm = find(q, y);
            final double pc = about(p, y), qc = about(q, y);
            cross(p, q, top, y, pk, pm, qk, qm, pa, pc, qa, qc);
            cross(p, q, y, bottom, pm < pl && p.ys[pm + 1] <= y ? pm + 1 : pm, pl, qm < ql && q.ys[qm + 1] <= y ? qm + 1 : qm, ql, pc, pb, qc, qb);
        }
    }

    /** Where both are nearly straight. Two that are close to each other all along are looked at in the middle too. */
    private void straight(Piece p, Piece q, double top, double bottom, double above, double below) {
        side(p, q, sideAt(p, q, top, above), top, top);
        final double middle = (top + bottom) / 2, near = 3 * mFine;
        if (Math.abs(above) < near && Math.abs(below) < near && !(mVerbs[p.curve] == Path.VERB_LINE && mVerbs[q.curve] == Path.VERB_LINE)) {
            side(p, q, sideAt(p, q, middle, 0), middle, middle);
        }
        side(p, q, sideAt(p, q, bottom, below), bottom, bottom);
    }

    private int sideAt(Piece p, Piece q, double y, double d) {
        if (Math.abs(d) < 3 * mFine) {
            if (y != mSeenY) mSeen = exact(p, y) - exact(q, y);
            mSeenY = y;
            d = mSeen;
        }
        return d > mSame ? 1 : d < -mSame ? -1 : 0;
    }

    private void side(Piece p, Piece q, int side, double from, double to) {
        if (side == 0) {
            // They touch. At a piece's end this can be where the chains change sides.
            if (from == p.top || from == q.top || from == p.bottom || from == q.bottom) level(from);
            return;
        }
        if (side == -mSide) crossing(p, q, mSideY, from, mSide);
        mSide = side;
        mSideY = to;
    }

    private void crossing(Piece p, Piece q, double above, double below, int side) {
        double dAbove = exact(p, above) - exact(q, above), dBelow = exact(p, below) - exact(q, below);
        double y = (above + below) / 2;
        for (int i = 0; i < 60; i++) {
            y = above + (below - above) * dAbove / (dAbove - dBelow);
            if (!(y > above && y < below)) y = (above + below) / 2;
            if (below - above <= mSame * 1e-6) break;
            final double d = exact(p, y) - exact(q, y);
            if (Math.abs(d) <= mSame * 1e-3) break;
            // Halving the distance of the end that stays keeps both ends moving.
            if (d > 0 == side > 0) {
                above = y;
                dAbove = d;
                dBelow /= 2;
            } else {
                below = y;
                dBelow = d;
                dAbove /= 2;
            }
        }
        remember(p, y);
        remember(q, y);
        level(y);
    }

    private void remember(Piece p, double y) {
        if (p.crossings == p.crossLevels.length) {
            final int size = Math.max(4, p.crossings * 2);
            p.crossLevels = Arrays.copyOf(p.crossLevels, size);
            p.crossYs = p.crossYs == null ? new double[size] : Arrays.copyOf(p.crossYs, size);
            p.crossTs = p.crossTs == null ? new double[size] : Arrays.copyOf(p.crossTs, size);
        }
        p.crossYs[p.crossings] = y;
        p.crossTs[p.crossings++] = paramAt(p, y);
    }

    private void level(double y) {
        if (mLevelCount == mLevels.length) mLevels = Arrays.copyOf(mLevels, mLevelCount * 2);
        mLevels[mLevelCount++] = y;
    }

    private void levels() {
        for (int i = 0; i < mChainCount; i++) {
            level(mChains[i].top.top);
            level(mChains[i].bottom.bottom);
        }
        Arrays.sort(mLevels, 0, mLevelCount);
        int n = 0;
        for (int i = 0; i < mLevelCount; i++) {
            if (n == 0 || mLevels[i] - mLevels[n - 1] > mSame / 4) mLevels[n++] = mLevels[i];
        }
        mLevelCount = n;
        for (int i = 0; i < mChainCount; i++) {
            mChains[i].first = levelOf(mChains[i].top.top);
            mChains[i].last = levelOf(mChains[i].bottom.bottom);
        }
        for (int i = 0; i < mCount; i++) {
            final Piece p = mPieces[i];
            for (int k = 0; k < p.crossings; k++) p.crossLevels[k] = levelOf(p.crossYs[k]);
        }
        Arrays.sort(mChains, 0, mChainCount, (a, b) -> Integer.compare(a.first, b.first));
    }

    private int levelOf(double y) {
        final int i = Arrays.binarySearch(mLevels, 0, mLevelCount, y);
        return i >= 0 ? i : -i - 2;
    }

    // --- from band to band -------------------------------------------------------------------

    private void sweep(Path one, Path two, Path.Op op, boolean outside) {
        final boolean evenOdd1 = one.getFillType() == Path.FillType.EVEN_ODD || one.getFillType() == Path.FillType.INVERSE_EVEN_ODD;
        final boolean evenOdd2 = two.getFillType() == Path.FillType.EVEN_ODD || two.getFillType() == Path.FillType.INVERSE_EVEN_ODD;
        final boolean inverse1 = one.isInverseFillType(), inverse2 = two.isInverseFillType();
        final Chain[] active = new Chain[mChainCount];
        Chain[] edges = new Chain[mChainCount], before = new Chain[mChainCount];
        int n = 0, next = 0, beforeCount = 0;
        for (int level = 0; level < mLevelCount; level++) {
            int kept = 0;
            for (int i = 0; i < n; i++) if (active[i].last > level) active[kept++] = active[i];
            n = kept;
            for (; next < mChainCount && mChains[next].first <= level; next++) {
                if (mChains[next].last > level) active[n++] = mChains[next];
            }
            int count = 0;
            if (n > 0) {
                order(active, n, mLevels[level], mLevels[level + 1]);
                int wind1 = 0, wind2 = 0;
                boolean inside = false;
                for (int i = 0; i < n; ) {
                    // Those that lie on each other count as one.
                    Chain edge = active[i];
                    do {
                        final Chain c = active[i];
                        if (c.second) wind2 += c.turn; else wind1 += c.turn;
                        if (edge.run < 0) edge = c;
                        i++;
                    } while (i < n && active[i].same);
                    final boolean now = result(op, (evenOdd1 ? (wind1 & 1) != 0 : wind1 != 0) != inverse1, (evenOdd2 ? (wind2 & 1) != 0 : wind2 != 0) != inverse2) != outside;
                    if (now != inside) edges[count++] = edge;
                    inside = now;
                }
            }
            join(level, before, beforeCount, edges, count);
            final Chain[] swap = before;
            before = edges;
            beforeCount = count;
            edges = swap;
        }
    }

    /** Sorts the chains of a band from left to right and marks those that lie on the one before. */
    private void order(Chain[] active, int n, double top, double bottom) {
        // Not the middle: two shapes that touch there would look like one.
        final double y = top + (bottom - top) * 0.4127, other = top + (bottom - top) * 0.7891;
        for (int i = 0; i < n; i++) {
            final Chain c = active[i];
            c.x = about(c, y);
            c.exact = mVerbs[c.at.curve] == Path.VERB_LINE;
            c.same = false;
        }
        sort(active, n);
        boolean again = false;
        for (int i = 1; i < n; i++) {
            final Chain p = active[i - 1], q = active[i];
            if (q.x - p.x > 3 * mFine || p.exact && q.exact) continue;
            if (!p.exact) p.x = exact(p, y);
            if (!q.exact) q.x = exact(q, y);
            p.exact = q.exact = again = true;
        }
        if (again) sort(active, n);
        for (int i = 1; i < n; i++) {
            final Chain p = active[i - 1], q = active[i];
            if (q.x - p.x > mSame) continue;
            final double d = exact(q, other) - exact(p, other);
            if (Math.abs(d) <= mSame) {
                q.same = true;
            } else if (d < 0 && !p.same) {
                active[i - 1] = q;
                active[i] = p;
            }
        }
    }

    private static void sort(Chain[] a, int n) {
        for (int i = 1; i < n; i++) {
            final Chain c = a[i];
            int k = i;
            for (; k > 0 && a[k - 1].x > c.x; k--) a[k] = a[k - 1];
            a[k] = c;
        }
    }

    /** At a level: edges of the band above that do not go on, and new ones of the band below, are joined in pairs. */
    private void join(int level, Chain[] above, int aboveCount, Chain[] below, int belowCount) {
        final int wanted = 1, goesOn = 2;
        for (int i = 0; i < belowCount; i++) below[i].state = wanted;
        int n = 0;
        for (int i = 0; i < aboveCount; i++) {
            final Chain c = above[i];
            if (c.state == wanted) {
                c.state = goesOn;
            } else {
                place(c.run * 2 + 1, c, level);
                n = insert(n, c.run * 2 + 1);
                c.run = -1;
            }
        }
        for (int i = 0; i < belowCount; i++) {
            final Chain c = below[i];
            if (c.state == wanted) {
                c.run = mRuns++;
                if (c.run * 2 == mEndPiece.length) {
                    mEndPiece = Arrays.copyOf(mEndPiece, mRuns * 4);
                    mRunT = Arrays.copyOf(mRunT, mRuns * 4);
                    mRunX = Arrays.copyOf(mRunX, mRuns * 4);
                    mRunY = Arrays.copyOf(mRunY, mRuns * 4);
                    mJoined = Arrays.copyOf(mJoined, mRuns * 4);
                }
                place(c.run * 2, c, level);
                n = insert(n, c.run * 2);
            }
            c.state = 0;
        }
        for (int i = 0; i + 1 < n; i += 2) {
            // Among ends at one place, one from above goes on with one from below, best with its own curve.
            int with = i + 1, best = -1;
            for (int k = i + 1; k < n && mRunX[mEnds[k]] - mRunX[mEnds[i]] <= 2 * mSame; k++) {
                final int a = mEnds[i], b = mEnds[k];
                final int good = ((a ^ b) & 1) + (mEndPiece[a].curve == mEndPiece[b].curve && mRunT[a] == mRunT[b] ? 2 : 0);
                if (good > best) {
                    best = good;
                    with = k;
                }
            }
            final int b = mEnds[with];
            for (int k = with; k > i + 1; k--) mEnds[k] = mEnds[k - 1];
            mEnds[i + 1] = b;
            mJoined[mEnds[i]] = b;
            mJoined[b] = mEnds[i];
        }
    }

    private int[] mEnds = new int[16];

    private int insert(int n, int end) {
        if (n == mEnds.length) mEnds = Arrays.copyOf(mEnds, n * 2);
        int k = n;
        for (; k > 0 && mRunX[mEnds[k - 1]] > mRunX[end]; k--) mEnds[k] = mEnds[k - 1];
        mEnds[k] = end;
        return n + 1;
    }

    /** Where a chain is at a level. */
    private void place(int end, Chain c, int level) {
        final double y = mLevels[level];
        Piece p = level == c.first ? c.top : level == c.last ? c.bottom : at(c, y);
        double t = Double.NaN;
        if (level == c.first) {
            t = p.topT;
        } else if (level == c.last) {
            t = p.bottomT;
        } else {
            for (Piece q : new Piece[] {p, p.above, p.below}) {
                for (int k = 0; q != null && k < q.crossings; k++) {
                    if (q.crossLevels[k] != level || t == t) continue;
                    p = q;
                    t = q.crossTs[k];
                }
            }
            if (t != t) t = paramAt(p, y);
        }
        mEndPiece[end] = p;
        mRunT[end] = t;
        mRunX[end] = coordinate(p.curve, 0, t);
        mRunY[end] = coordinate(p.curve, 1, t);
    }

    private double coordinate(int curve, int axis, double t) {
        if (t == 0) return mPoints[curve * 8 + axis];
        if (t == 1) return mPoints[curve * 8 + axis + 2 * (mVerbs[curve] == Path.VERB_LINE ? 1 : mVerbs[curve] == Path.VERB_QUAD ? 2 : 3)];
        return value(axis == 0 ? mX : mY, curve, t);
    }

    // --- the result --------------------------------------------------------------------------

    // A contour's parts of curves: curve, and from which parameter to which.
    private int[] mPartCurve = new int[32];
    private double[] mFrom = new double[32], mTo = new double[32];
    private int mParts;

    private void write(Path out) {
        final boolean[] done = new boolean[mRuns];
        for (int r = 0; r < mRuns; r++) {
            if (done[r]) continue;
            mParts = 0;
            double left = Double.MAX_VALUE, top = left, right = -left, bottom = -left;
            for (int in = r * 2; !done[in >> 1]; in = mJoined[in ^ 1]) {  // the end at which the contour enters an edge
                done[in >> 1] = true;
                final boolean down = (in & 1) == 0;
                final Piece last = mEndPiece[in ^ 1];
                for (Piece p = mEndPiece[in]; p != null; p = down ? p.below : p.above) {
                    part(p.curve, p == mEndPiece[in] ? mRunT[in] : down ? p.topT : p.bottomT, p == last ? mRunT[in ^ 1] : down ? p.bottomT : p.topT);
                    left = Math.min(left, p.left);
                    right = Math.max(right, p.right);
                    if (p == last) break;
                }
                top = Math.min(top, mRunY[in & ~1]);
                bottom = Math.max(bottom, mRunY[in | 1]);
            }
            if (right - left > mSame && bottom - top > mSame && mParts > 0) contour(out);
        }
    }

    private void part(int curve, double from, double to) {
        if (from == to) return;
        if (mParts > 0 && goesOn(mParts - 1, curve, from, to)) {
            mTo[mParts - 1] = to;
            return;
        }
        if (mParts == mPartCurve.length) {
            mPartCurve = Arrays.copyOf(mPartCurve, mParts * 2);
            mFrom = Arrays.copyOf(mFrom, mParts * 2);
            mTo = Arrays.copyOf(mTo, mParts * 2);
        }
        mPartCurve[mParts] = curve;
        mFrom[mParts] = from;
        mTo[mParts++] = to;
    }

    /** Whether this is the next part of the same curve. */
    private boolean goesOn(int part, int curve, double from, double to) {
        return mPartCurve[part] == curve && mTo[part] == from && mFrom[part] < from == from < to;
    }

    private void contour(Path out) {
        int n = mParts;
        if (n > 1 && goesOn(n - 1, mPartCurve[0], mFrom[0], mTo[0])) {  // it was entered in the middle of a curve
            mFrom[0] = mFrom[--n];
        }
        mPenX = mPenY = Float.NaN;
        mAtX = (float) coordinate(mPartCurve[0], 0, mFrom[0]);
        mAtY = (float) coordinate(mPartCurve[0], 1, mFrom[0]);
        out.moveTo(mAtX, mAtY);
        for (int k = 0; k < n; k++) {
            curve(out, mPartCurve[k], mFrom[k], mTo[k]);
            final int next = k + 1 < n ? k + 1 : 0;
            final double x = coordinate(mPartCurve[next], 0, mFrom[next]), y = coordinate(mPartCurve[next], 1, mFrom[next]);
            if (Math.abs(x - mAtX) > 2 * mSame || Math.abs(y - mAtY) > 2 * mSame) line(out, (float) x, (float) y);
        }
        out.close();
    }

    private float mAtX, mAtY;    // where the contour is
    private float mPenX, mPenY;  // where the line that ends there started, or NaN

    private void line(Path out, float x, float y) {
        final double dx = (double) mAtX - mPenX, dy = (double) mAtY - mPenY;
        if (dx * ((double) y - mPenY) == dy * ((double) x - mPenX) && dx * ((double) x - mAtX) + dy * ((double) y - mAtY) > 0) {
            out.setLastPoint(x, y);  // straight on
        } else {
            out.lineTo(x, y);
            mPenX = mAtX;
            mPenY = mAtY;
        }
        mAtX = x;
        mAtY = y;
    }

    /** Appends the part of a curve between two parameters, backwards if the second is the smaller one. */
    private void curve(Path out, int c, double from, double to) {
        final int verb = mVerbs[c];
        final float x = (float) coordinate(c, 0, to), y = (float) coordinate(c, 1, to);
        if (verb == Path.VERB_LINE) {
            line(out, x, y);
            return;
        }
        if (verb == Path.VERB_QUAD) {
            out.quadTo((float) blend(c, 0, from, to, to), (float) blend(c, 1, from, to, to), x, y);
        } else {
            out.cubicTo((float) blend(c, 0, from, from, to), (float) blend(c, 1, from, from, to), (float) blend(c, 0, from, to, to), (float) blend(c, 1, from, to, to), x, y);
        }
        mAtX = x;
        mAtY = y;
        mPenX = mPenY = Float.NaN;
    }

    /** The curve's blossom: its control points between two parameters. A quad takes r and s. */
    private double blend(int c, int axis, double r, double s, double t) {
        final float[] p = mPoints;
        final int i = c * 8 + axis;
        final double a = p[i] + ((double) p[i + 2] - p[i]) * r, b = p[i + 2] + ((double) p[i + 4] - p[i + 2]) * r, ab = a + (b - a) * s;
        if (mVerbs[c] == Path.VERB_QUAD) return ab;
        final double d = p[i + 4] + ((double) p[i + 6] - p[i + 4]) * r, bd = b + (d - b) * s;
        return ab + (bd - ab) * t;
    }
}
