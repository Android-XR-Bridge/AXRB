package android.graphics;

/** A region's rectangles, from top to bottom and from left to right. Later changes to the region do not matter. */
public class RegionIterator {
    private final int[] mRows;
    private int mRow;       // where in mRows the current row begins
    private int mPart = 3;  // and the next part in it

    public RegionIterator(Region region) {
        mRows = region.rows();
    }

    public final boolean next(Rect r) {
        if (r == null) throw new NullPointerException("The Rect must be provided");
        if (mRow == mRows.length) return false;
        r.set(mRows[mRow + mPart], mRows[mRow], mRows[mRow + mPart + 1], mRows[mRow + 1]);
        mPart += 2;
        if (mPart == 3 + mRows[mRow + 2]) {
            mRow += mPart;
            mPart = 3;
        }
        return true;
    }
}
