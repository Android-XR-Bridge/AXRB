package android.graphics;

/** Multiplies the colors by one color and adds another; the alpha stays. */
public class LightingColorFilter extends ColorFilter {
    private final int mMul, mAdd;

    public LightingColorFilter(int mul, int add) {
        mMul = mul;
        mAdd = add;
    }

    public int getColorMultiply() {
        return mMul;
    }

    public int getColorAdd() {
        return mAdd;
    }

    @Override
    int[] spec() {
        final float[] m = new float[20];
        for (int row = 0; row < 3; row++) {
            m[row * 6] = (mMul >> 16 - 8 * row & 255) / 255f;
            m[row * 5 + 4] = mAdd >> 16 - 8 * row & 255;
        }
        m[18] = 1;
        return bits(m);
    }

    @Override
    public boolean equals(Object o) {
        return o instanceof LightingColorFilter && ((LightingColorFilter) o).mMul == mMul && ((LightingColorFilter) o).mAdd == mAdd;
    }

    @Override
    public int hashCode() {
        return 31 * mMul + mAdd;
    }
}
