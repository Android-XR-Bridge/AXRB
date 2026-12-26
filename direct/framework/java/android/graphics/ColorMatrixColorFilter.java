package android.graphics;

/** Computes red, green, blue and alpha as a ColorMatrix says. */
public class ColorMatrixColorFilter extends ColorFilter {
    private final ColorMatrix mMatrix;

    public ColorMatrixColorFilter(ColorMatrix matrix) {
        mMatrix = new ColorMatrix(matrix);
    }

    public ColorMatrixColorFilter(float[] array) {
        if (array.length < 20) throw new ArrayIndexOutOfBoundsException();
        mMatrix = new ColorMatrix(array);
    }

    public void getColorMatrix(ColorMatrix colorMatrix) {
        colorMatrix.set(mMatrix);
    }

    @Override
    int[] spec() {
        return bits(mMatrix.getArray());
    }

    @Override
    boolean scales() {
        final float[] m = mMatrix.getArray();
        return m[3] == 0 && m[8] == 0 && m[13] == 0 && m[15] == 0 && m[16] == 0 && m[17] == 0 && m[18] >= 0 && m[18] <= 1 && m[19] == 0;
    }
}
