package android.graphics;

import android.os.Parcel;
import android.os.Parcelable;
import java.util.Arrays;

/**
 * An area made of whole pixels. Without rows it is one rectangle or nothing. Otherwise it is cut from top to bottom wherever its left and
 * right borders change, so that the same area always has the same rows.
 */
public class Region implements Parcelable {
    public enum Op {
        DIFFERENCE, INTERSECT, UNION, XOR, REVERSE_DIFFERENCE, REPLACE
    }

    private static final int[] NONE = new int[0];

    private int mLeft, mTop, mRight, mBottom;  // all 0 if there is nothing
    /** Of each row: top, bottom, how many numbers follow, then left and right of its parts. Nobody changes an array once it is here. */
    private int[] mRows;

    public Region() {}

    public Region(Region region) {
        set(region);
    }

    public Region(Rect r) {
        set(r);
    }

    public Region(int left, int top, int right, int bottom) {
        set(left, top, right, bottom);
    }

    public void setEmpty() {
        mLeft = mTop = mRight = mBottom = 0;
        mRows = null;
    }

    /** Always true, unlike the others. */
    public boolean set(Region region) {
        mLeft = region.mLeft;
        mTop = region.mTop;
        mRight = region.mRight;
        mBottom = region.mBottom;
        mRows = region.mRows;
        return true;
    }

    public boolean set(Rect r) {
        return set(r.left, r.top, r.right, r.bottom);
    }

    public boolean set(int left, int top, int right, int bottom) {
        setEmpty();
        if (empty(left, top, right, bottom)) return false;
        mLeft = left;
        mTop = top;
        mRight = right;
        mBottom = bottom;
        return true;
    }

    /** Also those that are too large: Android takes them as empty. */
    private static boolean empty(int left, int top, int right, int bottom) {
        return left >= right || top >= bottom || right - left < 0 || bottom - top < 0 || right == Integer.MAX_VALUE || bottom == Integer.MAX_VALUE;
    }

    public boolean isEmpty() {
        return mLeft == mRight;
    }

    public boolean isRect() {
        return mRows == null && !isEmpty();
    }

    public boolean isComplex() {
        return mRows != null;
    }

    public Rect getBounds() {
        return new Rect(mLeft, mTop, mRight, mBottom);
    }

    public boolean getBounds(Rect r) {
        r.set(mLeft, mTop, mRight, mBottom);
        return !isEmpty();
    }

    public boolean contains(int x, int y) {
        if (x < mLeft || x >= mRight || y < mTop || y >= mBottom) return false;
        if (mRows == null) return true;
        for (int i = 0; i < mRows.length; i += 3 + mRows[i + 2]) {
            if (y >= mRows[i + 1]) continue;
            if (y < mRows[i]) return false;
            boolean inside = false;
            for (int k = i + 3, end = k + mRows[i + 2]; k < end && mRows[k] <= x; k++) inside = !inside;
            return inside;
        }
        return false;
    }

    public boolean quickContains(Rect r) {
        return quickContains(r.left, r.top, r.right, r.bottom);
    }

    public boolean quickContains(int left, int top, int right, int bottom) {
        return isRect() && left < right && top < bottom && mLeft <= left && mTop <= top && mRight >= right && mBottom >= bottom;
    }

    public boolean quickReject(Rect r) {
        return quickReject(r.left, r.top, r.right, r.bottom);
    }

    public boolean quickReject(int left, int top, int right, int bottom) {
        return isEmpty() || empty(left, top, right, bottom) || left >= mRight || right <= mLeft || top >= mBottom || bottom <= mTop;
    }

    public boolean quickReject(Region rgn) {
        return rgn.isEmpty() || quickReject(rgn.mLeft, rgn.mTop, rgn.mRight, rgn.mBottom);
    }

    public void translate(int dx, int dy) {
        translate(dx, dy, null);
    }

    public void translate(int dx, int dy, Region dst) {
        final Region to = dst != null ? dst : this;
        // No farther than numbers go.
        dx = (int) Math.max(-(long) Integer.MAX_VALUE - mLeft, Math.min((long) Integer.MAX_VALUE - mRight, dx));
        dy = (int) Math.max(-(long) Integer.MAX_VALUE - mTop, Math.min((long) Integer.MAX_VALUE - mBottom, dy));
        final int[] rows = mRows != null ? mRows.clone() : null;
        for (int i = 0; rows != null && i < rows.length; ) {
            rows[i] += dy;
            rows[i + 1] += dy;
            final int end = i + 3 + rows[i + 2];
            for (i += 3; i < end; i++) rows[i] += dx;
        }
        if (rows == null) {
            to.set(mLeft + dx, mTop + dy, mRight + dx, mBottom + dy);
        } else {
            final int left = mLeft + dx, top = mTop + dy;
            to.mRight = mRight + dx;
            to.mBottom = mBottom + dy;
            to.mLeft = left;
            to.mTop = top;
            to.mRows = rows;
        }

    }

    // --- operations -------------------------------------------------------------------------

    public boolean op(Rect r, Op op) {
        return op(r.left, r.top, r.right, r.bottom, op);
    }

    public boolean op(int left, int top, int right, int bottom, Op op) {
        return op(this, new Region(left, top, right, bottom), op);
    }

    public boolean op(Region region, Op op) {
        return op(this, region, op);
    }

    public boolean op(Rect rect, Region region, Op op) {
        return op(new Region(rect), region, op);
    }

    public final boolean union(Rect r) {
        return op(r, Op.UNION);
    }

    /** Whether something is left. */
    public boolean op(Region region1, Region region2, Op op) {
        final Region a = region1, b = region2;
        final boolean apart = a.quickReject(b);
        switch (op) {
            case REPLACE:
                set(b);
                return !isEmpty();
            case REVERSE_DIFFERENCE:
                return op(b, a, Op.DIFFERENCE);
            case DIFFERENCE:
                if (!apart) break;
                set(a);
                return !isEmpty();
            case INTERSECT:
                if (apart) {
                    setEmpty();
                } else if (a.mRows == null && b.mRows == null) {
                    set(Math.max(a.mLeft, b.mLeft), Math.max(a.mTop, b.mTop), Math.min(a.mRight, b.mRight), Math.min(a.mBottom, b.mBottom));
                } else if (a.quickContains(b.mLeft, b.mTop, b.mRight, b.mBottom)) {
                    set(b);
                } else if (b.quickContains(a.mLeft, a.mTop, a.mRight, a.mBottom)) {
                    set(a);
                } else {
                    break;
                }
                return !isEmpty();
            case UNION:
                if (a.isEmpty() || b.quickContains(a.mLeft, a.mTop, a.mRight, a.mBottom)) {
                    set(b);
                } else if (b.isEmpty() || a.quickContains(b.mLeft, b.mTop, b.mRight, b.mBottom)) {
                    set(a);
                } else {
                    break;
                }
                return !isEmpty();
            default:
                break;
        }
        final int[] ra = a.rows(), rb = b.rows();
        final Rows out = new Rows(ra.length + rb.length + 16);
        int i = 0, k = 0, y = Integer.MIN_VALUE;
        while (i < ra.length || k < rb.length) {
            final int topA = i < ra.length ? ra[i] : Integer.MAX_VALUE, topB = k < rb.length ? rb[k] : Integer.MAX_VALUE;
            if (y < topA && y < topB) y = Math.min(topA, topB);
            final boolean inA = topA <= y, inB = topB <= y;
            final int end = Math.min(inA ? ra[i + 1] : topA, inB ? rb[k + 1] : topB);
            out.start(y, end);
            int p = i + 3, q = k + 3, from = 0;
            final int endA = inA ? p + ra[i + 2] : p, endB = inB ? q + rb[k + 2] : q;
            boolean insideA = false, insideB = false, inside = false;
            while (p < endA || q < endB) {
                final int x = p == endA ? rb[q] : q == endB ? ra[p] : Math.min(ra[p], rb[q]);
                if (p < endA && ra[p] == x) {
                    p++;
                    insideA = !insideA;
                }
                if (q < endB && rb[q] == x) {
                    q++;
                    insideB = !insideB;
                }
                final boolean now = op == Op.INTERSECT ? insideA && insideB : op == Op.UNION ? insideA || insideB : op == Op.XOR ? insideA != insideB : insideA && !insideB;
                if (now == inside) continue;
                if (now) from = x;
                else out.add(from, x);
                inside = now;
            }
            out.end();
            y = end;
            if (inA && ra[i + 1] == y) i = endA;
            if (inB && rb[k + 1] == y) k = endB;
        }
        return out.into(this);
    }

    int[] rows() {
        return mRows != null ? mRows : isEmpty() ? NONE : new int[] {mTop, mBottom, 2, mLeft, mRight};
    }

    /** Collects rows from top to bottom, and in them parts from left to right. */
    private static final class Rows {
        private int[] mAll;
        private int mCount, mRow, mLast = -1;
        private int mLeft = Integer.MAX_VALUE, mRight = Integer.MIN_VALUE;

        Rows(int room) {
            mAll = new int[room];
        }

        void start(int top, int bottom) {
            mRow = mCount;
            put(top);
            put(bottom);
            put(0);
        }

        private void put(int v) {
            if (mCount == mAll.length) mAll = Arrays.copyOf(mAll, mCount * 2);
            mAll[mCount++] = v;
        }

        void add(int left, int right) {
            if (mCount > mRow + 3 && mAll[mCount - 1] == left) {
                mAll[mCount - 1] = right;
            } else {
                put(left);
                put(right);
            }
        }

        void end() {
            final int n = mCount - mRow - 3;
            if (n == 0) {
                mCount = mRow;
                return;
            }
            mAll[mRow + 2] = n;
            if (mLast >= 0 && mAll[mLast + 1] == mAll[mRow] && Arrays.equals(mAll, mLast + 2, mRow, mAll, mRow + 2, mCount)) {
                mAll[mLast + 1] = mAll[mRow + 1];  // the row above goes on
                mCount = mRow;
                return;
            }
            mLeft = Math.min(mLeft, mAll[mRow + 3]);
            mRight = Math.max(mRight, mAll[mCount - 1]);
            mLast = mRow;
        }

        boolean into(Region to) {
            if (mCount == 0) {
                to.setEmpty();
                return false;
            }
            final int top = mAll[0], bottom = mAll[mLast + 1];
            to.set(mLeft, top, mRight, bottom);
            if (mCount > 5) to.mRows = Arrays.copyOf(mAll, mCount);
            return true;
        }
    }

    // --- paths ------------------------------------------------------------------------------

    /** The pixels whose centres the path covers. A centre on its border counts at the right and at the bottom only, as on Android. */
    public boolean setPath(Path path, Region clip) {
        final Region within = new Region(clip);
        final boolean outside = path.isInverseFillType();
        float finite = 0;
        for (int i = 0; i < path.mCount; i++) finite *= path.mOps[i];
        if (within.isEmpty() || finite != 0 || path.mCount == 0) {
            if (outside) set(within);
            else setEmpty();
            return !isEmpty();
        }
        final Edges edges = new Edges(within.mTop, within.mBottom);
        edges.read(path);
        final boolean all = path.getFillType() == Path.FillType.WINDING || path.getFillType() == Path.FillType.INVERSE_WINDING;
        edges.fill(all, outside, within.mLeft, within.mRight).into(this);
        return within.mRows != null ? op(within, Op.INTERSECT) : !isEmpty();
    }

    /**
     * A path's lines, each with the pixel rows whose middles it crosses. Android cuts the ends of lines to 1/64 of a pixel, and slopes to
     * 1/65536. The same is done here, for the same pixels.

     */
    private static final class Edges {
        private final int mTop, mBottom;
        private int mCount;
        private int[] mFirst = new int[32], mEnd = new int[32], mTurn = new int[32];
        private long[] mX = new long[32], mStep = new long[32];  // in the middle of its first row, and from row to row, in 1/65536 of a pixel

        Edges(int top, int bottom) {
            mTop = top;
            mBottom = bottom;
        }

        void read(Path path) {
            final float[] ops = path.mOps;
            double x = 0, y = 0, startX = 0, startY = 0;
            for (int i = 0; i < path.mCount; ) {
                final int verb = (int) ops[i++];
                if (verb == Path.VERB_MOVE || verb == Path.VERB_CLOSE) {
                    line(x, y, startX, startY);
                    if (verb == Path.VERB_MOVE) {
                        startX = ops[i++];
                        startY = ops[i++];
                    }
                    x = startX;
                    y = startY;
                    continue;
                }
                final int n = verb == Path.VERB_LINE ? 2 : verb == Path.VERB_QUAD ? 4 : 6;
                final double toX = ops[i + n - 2], toY = ops[i + n - 1];
                if (n == 4) {
                    curve(x, y, x + (ops[i] - x) * 2 / 3, y + (ops[i + 1] - y) * 2 / 3, toX + (ops[i] - toX) * 2 / 3, toY + (ops[i + 1] - toY) * 2 / 3, toX, toY);
                } else if (n == 6) {
                    curve(x, y, ops[i], ops[i + 1], ops[i + 2], ops[i + 3], toX, toY);
                } else {
                    line(x, y, toX, toY);
                }
                x = toX;
                y = toY;
                i += n;
            }
            line(x, y, startX, startY);
        }

        private void curve(double x0, double y0, double x1, double y1, double x2, double y2, double x3, double y3) {
            if (Math.max(Math.max(y0, y1), Math.max(y2, y3)) < mTop || Math.min(Math.min(y0, y1), Math.min(y2, y3)) > mBottom) return;
            // So many lines that none is more than 1/50 of a pixel off.
            final double bend = Math.max(Math.hypot(x0 - 2 * x1 + x2, y0 - 2 * y1 + y2), Math.hypot(x1 - 2 * x2 + x3, y1 - 2 * y2 + y3));
            final int n = (int) Math.min(2000, Math.ceil(Math.sqrt(bend * 0.75 * 50)));
            double x = x0, y = y0;
            for (int i = 1; i < n; i++) {
                final double t = (double) i / n, u = 1 - t, a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
                final double toX = a * x0 + b * x1 + c * x2 + d * x3, toY = a * y0 + b * y1 + c * y2 + d * y3;
                line(x, y, toX, toY);
                x = toX;
                y = toY;
            }
            line(x, y, x3, y3);
        }

        private void line(double fromX, double fromY, double toX, double toY) {
            final boolean down = toY > fromY;
            final double far = 1L << 38;  // so that nothing here needs more than 64 bits
            final long x0 = (long) Math.max(-far, Math.min(far, (down ? fromX : toX) * 64)), y0 = (long) Math.max(-far, Math.min(far, (down ? fromY : toY) * 64));
            final long x1 = (long) Math.max(-far, Math.min(far, (down ? toX : fromX) * 64)), y1 = (long) Math.max(-far, Math.min(far, (down ? toY : fromY) * 64));
            final long first = Math.max(mTop, y0 + 32 >> 6), end = Math.min(mBottom, y1 + 32 >> 6);
            if (first >= end) return;
            final int i = mCount++;
            if (i == mFirst.length) {
                mFirst = Arrays.copyOf(mFirst, i * 2);
                mEnd = Arrays.copyOf(mEnd, i * 2);
                mTurn = Arrays.copyOf(mTurn, i * 2);
                mX = Arrays.copyOf(mX, i * 2);
                mStep = Arrays.copyOf(mStep, i * 2);
            }
            mFirst[i] = (int) first;
            mEnd[i] = (int) end;
            mTurn[i] = down ? 1 : -1;
            mStep[i] = (x1 - x0 << 16) / (y1 - y0);
            mX[i] = x0 + (mStep[i] * ((y0 + 32 >> 6 << 6) + 32 - y0) >> 16) << 10;
            mX[i] += mStep[i] * (first - (y0 + 32 >> 6));
        }

        Rows fill(boolean winding, boolean outside, int left, int right) {
            final Rows out = new Rows(256);
            final long[] order = new long[mCount];
            for (int i = 0; i < mCount; i++) order[i] = (long) mFirst[i] << 32 | i;
            Arrays.sort(order);
            int[] now = new int[16];
            int crossed = 0, next = 0;
            for (int y = mTop; y < mBottom; ) {
                int kept = 0;
                boolean upright = true;
                int until = mBottom;  // up to there every row is like this one, if all lines are upright
                for (int i = 0; i < crossed; i++) {
                    if (mEnd[now[i]] > y) now[kept++] = now[i];
                }
                crossed = kept;
                for (; next < mCount && order[next] >> 32 <= y; next++) {
                    if (crossed == now.length) now = Arrays.copyOf(now, crossed * 2);
                    now[crossed++] = (int) order[next];
                }
                if (next < mCount) until = Math.min(until, (int) (order[next] >> 32));
                if (crossed == 0 && !outside) {
                    if (next == mCount) break;
                    y = until;
                    continue;
                }
                for (int i = 0; i < crossed; i++) {
                    final int e = now[i];
                    until = Math.min(until, mEnd[e]);
                    upright &= mStep[e] == 0;
                    int k = i;
                    for (; k > 0 && mX[now[k - 1]] > mX[e]; k--) now[k] = now[k - 1];
                    now[k] = e;
                }
                final int end = upright ? until : y + 1;
                out.start(y, end);
                int turns = 0, from = left;
                boolean inside = outside;
                for (int i = 0; i <= crossed; i++) {
                    if (i < crossed) turns += winding ? mTurn[now[i]] : 1;
                    final boolean in = i < crossed && (winding ? turns != 0 : (turns & 1) != 0) != outside;
                    if (in == inside) continue;
                    final int x = i == crossed ? right : (int) Math.max(left, Math.min(right, mX[now[i]] + 0x8000 >> 16));

                    if (in) from = x;
                    else if (from < x) out.add(from, x);
                    inside = in;
                }
                out.end();
                for (int i = 0; i < crossed; i++) mX[now[i]] += mStep[now[i]];
                y = end;
            }
            return out;
        }
    }

    public Path getBoundaryPath() {
        final Path path = new Path();
        getBoundaryPath(path);
        return path;
    }

    /** Adds the outlines, clockwise around the area. */
    public boolean getBoundaryPath(Path path) {
        if (isEmpty()) return false;
        if (mRows == null) {
            path.addRect(mLeft, mTop, mRight, mBottom, Path.Direction.CW);
            return true;
        }
        // Every part's left side goes up and its right side down.
        final int[] rows = mRows, next = new int[rows.length], ends = new int[rows.length];  // which side follows a side, and at which height
        for (int above = -1, row = 0; row <= rows.length; ) {
            final boolean last = row == rows.length, touch = above >= 0 && !last && rows[above + 1] == rows[row];
            if (above >= 0) join(above, touch ? row : -1, rows[above + 1], next, ends);
            if (last) break;
            if (!touch) join(-1, row, rows[row], next, ends);
            above = row;
            row += 3 + rows[row + 2];
        }
        for (int first = 0; first < rows.length; first++) {
            boolean begun = false;
            for (int i = first; next[i] != 0; ) {
                final int to = next[i];
                next[i] = 0;  // done
                if (rows[i] != rows[to]) {  // else straight on
                    if (begun) path.lineTo(rows[i], ends[i]);
                    else path.moveTo(rows[i], ends[i]);
                    path.lineTo(rows[to], ends[i]);
                    begun = true;
                }
                i = to;
            }
            if (begun) path.close();
        }
        return true;
    }

    /**
     * At the height y the sides of the row above and of the row below (-1: none), from left to right, belong together in pairs: between the
     * two of a pair the area has a border there. One of them ends at y, and the other one begins.
     */
    private void join(int above, int below, int y, int[] next, int[] ends) {
        final int[] rows = mRows;
        int i = above + 3, k = below + 3, one = 0;
        final int endI = above < 0 ? i : i + rows[above + 2], endK = below < 0 ? k : k + rows[below + 2];
        boolean pair = false, oneEnds = false;
        while (i < endI || k < endK) {
            final boolean up = k == endK || i < endI && rows[i] <= rows[k];
            final int side = up ? i++ : k++;
            final boolean left = (side - (up ? above : below) - 3 & 1) == 0, stops = up != left;  // a left side ends at its top
            if (pair) {
                final int from = oneEnds ? one : side;
                next[from] = oneEnds ? side : one;
                ends[from] = y;
            }
            one = side;
            oneEnds = stops;
            pair = !pair;
        }
    }

    // --- the rest ---------------------------------------------------------------------------

    @Override
    public boolean equals(Object obj) {
        if (!(obj instanceof Region)) return false;
        final Region r = (Region) obj;
        return mLeft == r.mLeft && mTop == r.mTop && mRight == r.mRight && mBottom == r.mBottom && Arrays.equals(mRows, r.mRows);
    }

    @Override
    public String toString() {
        final StringBuilder s = new StringBuilder("SkRegion(");
        final Rect r = new Rect();
        for (final RegionIterator i = new RegionIterator(this); i.next(r); ) {
            s.append('(').append(r.left).append(',').append(r.top).append(',').append(r.right).append(',').append(r.bottom).append(')');
        }
        return s.append(')').toString();
    }

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel p, int flags) {
        p.writeIntArray(rows());
    }

    public static final Parcelable.Creator<Region> CREATOR = new Parcelable.Creator<Region>() {
        @Override
        public Region createFromParcel(Parcel p) {
            final int[] rows = p.createIntArray();
            final Region region = new Region();
            final Rows out = new Rows(rows.length + 1);
            for (int i = 0; i < rows.length; ) {
                out.start(rows[i], rows[i + 1]);
                final int end = i + 3 + rows[i + 2];
                for (i += 3; i < end; i += 2) out.add(rows[i], rows[i + 1]);
                out.end();
            }
            out.into(region);
            return region;
        }

        @Override
        public Region[] newArray(int size) {
            return new Region[size];
        }
    };
}
