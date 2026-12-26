package android.graphics;

import java.util.Arrays;

/** Four rows of five numbers: R' = a[0]*R + a[1]*G + a[2]*B + a[3]*A + a[4], and so on for G, B and A, all from 0 to 255. */
public class ColorMatrix {
    private final float[] mArray = new float[20];

    public ColorMatrix() {
        reset();
    }

    public ColorMatrix(float[] src) {
        set(src);
    }

    public ColorMatrix(ColorMatrix src) {
        set(src);
    }

    public final float[] getArray() {
        return mArray;
    }

    public void reset() {
        setScale(1, 1, 1, 1);
    }

    public void set(ColorMatrix src) {
        set(src.mArray);
    }

    public void set(float[] src) {
        System.arraycopy(src, 0, mArray, 0, 20);
    }

    public void setScale(float rScale, float gScale, float bScale, float aScale) {
        Arrays.fill(mArray, 0);
        mArray[0] = rScale;
        mArray[6] = gScale;
        mArray[12] = bScale;
        mArray[18] = aScale;
    }

    /** Around the axis of red (0), green (1) or blue (2). */
    public void setRotate(int axis, float degrees) {
        if (axis < 0 || axis > 2) throw new RuntimeException();
        reset();
        final double radians = degrees * Math.PI / 180;
        final int from = (axis + 1) % 3, to = (axis + 2) % 3;
        mArray[from * 6] = mArray[to * 6] = (float) Math.cos(radians);
        mArray[from * 5 + to] = (float) Math.sin(radians);
        mArray[to * 5 + from] = -mArray[from * 5 + to];
    }

    /** First matB, then matA. */
    public void setConcat(ColorMatrix matA, ColorMatrix matB) {
        final float[] a = matA.mArray, b = matB.mArray, both = new float[20];
        for (int row = 0; row < 20; row += 5) {
            for (int column = 0; column < 5; column++) {
                float sum = column == 4 ? a[row + 4] : 0;
                for (int i = 0; i < 4; i++) sum += a[row + i] * b[5 * i + column];
                both[row + column] = sum;
            }
        }
        set(both);
    }

    public void preConcat(ColorMatrix prematrix) {
        setConcat(this, prematrix);
    }

    public void postConcat(ColorMatrix postmatrix) {
        setConcat(postmatrix, this);
    }

    /** 0 is grey, 1 changes nothing. */
    public void setSaturation(float sat) {
        reset();
        final float[] share = {0.213f * (1 - sat), 0.715f * (1 - sat), 0.072f * (1 - sat)};
        for (int row = 0; row < 3; row++) {
            for (int column = 0; column < 3; column++) mArray[5 * row + column] = share[column] + (row == column ? sat : 0);
        }
    }

    public void setRGB2YUV() {
        set(new float[] {0.299f, 0.587f, 0.114f, 0, 0, -0.16874f, -0.33126f, 0.5f, 0, 0, 0.5f, -0.41869f, -0.08131f, 0, 0, 0, 0, 0, 1, 0});
    }

    public void setYUV2RGB() {
        set(new float[] {1, 0, 1.402f, 0, 0, 1, -0.34414f, -0.71414f, 0, 0, 1, 1.772f, 0, 0, 0, 0, 0, 0, 1, 0});
    }

    @Override
    public boolean equals(Object obj) {
        if (!(obj instanceof ColorMatrix)) return false;
        for (int i = 0; i < 20; i++) {
            if (((ColorMatrix) obj).mArray[i] != mArray[i]) return false;
        }
        return true;
    }
}
