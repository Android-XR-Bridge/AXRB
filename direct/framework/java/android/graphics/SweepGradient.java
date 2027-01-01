package android.graphics;

import java.util.Arrays;

/** Colours round a centre, from the x axis clockwise. The renderer has no such brush, so Canvas draws a picture of it. */
public class SweepGradient extends Shader {
    private final float mCenterX, mCenterY;
    private final int[] mColors;
    private final float[] mPositions;
    private float[] mPlace;    // of the last picture
    private Bitmap mPicture;   // the last one, if it was asked for twice in a row

    public SweepGradient(float cx, float cy, int[] colors, float[] positions) {
        if (colors.length < 2) throw new IllegalArgumentException("needs >= 2 number of colors");
        if (positions != null && colors.length != positions.length) {
            throw new IllegalArgumentException("color and position arrays must be of equal length");
        }
        mCenterX = cx;
        mCenterY = cy;
        mColors = colors.clone();
        mPositions = positions != null ? positions.clone() : null;
    }

    public SweepGradient(float cx, float cy, int color0, int color1) {
        this(cx, cy, new int[] {color0, color1}, null);
    }

    @Override
    boolean needsPicture() {
        return true;
    }

    @Override
    Bitmap picture(Matrix matrix, int left, int top, int width, int height) {
        final Matrix toCanvas = new Matrix(), back = new Matrix();
        getLocalMatrix(toCanvas);
        toCanvas.postConcat(matrix);
        if (!toCanvas.invert(back)) return null;
        back.preTranslate(left, top);
        back.postTranslate(-mCenterX, -mCenterY);
        final float[] m = back.m, place = {m[Matrix.MSCALE_X], m[Matrix.MSKEW_Y], m[Matrix.MSKEW_X], m[Matrix.MSCALE_Y],
                m[Matrix.MTRANS_X], m[Matrix.MTRANS_Y], width, height};
        final boolean again = Arrays.equals(place, mPlace);
        if (again && mPicture != null) return mPicture;
        if (mPicture != null) mPicture.recycle();
        mPlace = place;
        final Bitmap picture = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
        Bitmap.nativeSweep(picture.mNativePtr, place, mColors, mPositions);
        mPicture = again ? picture : null;
        return picture;
    }

    @Override
    void drawn(Bitmap picture) {
        if (picture != mPicture) picture.recycle();
    }
}
