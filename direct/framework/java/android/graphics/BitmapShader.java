package android.graphics;

/** Paints with a bitmap: its first pixel is at the origin, and the tile modes say what is beyond its edges. */
public class BitmapShader extends Shader {
    public static final int FILTER_MODE_DEFAULT = 0;
    public static final int FILTER_MODE_NEAREST = 1;
    public static final int FILTER_MODE_LINEAR = 2;

    final Bitmap mBitmap;
    final TileMode mTileX, mTileY;
    private int mFilterMode = FILTER_MODE_DEFAULT;
    private BitmapShader mDecal;  // keeps its bitmap until it is drawn

    public BitmapShader(Bitmap bitmap, TileMode tileX, TileMode tileY) {
        if (bitmap == null) throw new IllegalArgumentException("Bitmap must be non-null");
        mBitmap = bitmap;
        mTileX = tileX;
        mTileY = tileY;
    }

    public int getFilterMode() {
        return mFilterMode;
    }

    /** By default the pixels are mixed, as Canvas.drawBitmap does here. */
    public void setFilterMode(int mode) {
        mFilterMode = mode;
    }

    /** With DECAL the same with empty pixels around the bitmap, else null. */
    private BitmapShader decal() {
        final int x = mTileX == TileMode.DECAL ? 1 : 0, y = mTileY == TileMode.DECAL ? 1 : 0;
        if (x + y == 0 || mBitmap.isRecycled()) return null;
        final Bitmap larger = Bitmap.createBitmap(mBitmap.getWidth() + 2 * x, mBitmap.getHeight() + 2 * y,
                mBitmap.getConfig() == Bitmap.Config.ALPHA_8 ? Bitmap.Config.ALPHA_8 : Bitmap.Config.ARGB_8888);
        larger.setDensity(mBitmap.getDensity());
        new Canvas(larger).drawBitmap(mBitmap, x, y, null);
        final BitmapShader shader = new BitmapShader(larger, x == 1 ? TileMode.CLAMP : mTileX, y == 1 ? TileMode.CLAMP : mTileY);
        final Matrix matrix = new Matrix();
        getLocalMatrix(matrix);
        matrix.preTranslate(-x, -y);
        shader.setLocalMatrix(matrix);
        shader.setFilterMode(mFilterMode);
        mDecal = shader;
        return shader;
    }

    @Override
    float[] nativeSpec() {
        final BitmapShader decal = decal();
        return decal != null ? decal.nativeSpec() : spec(mBitmap.mNativePtr);
    }

    @Override
    float[] nativeSpec(int color, ColorFilter filter) {
        final BitmapShader decal = decal();
        if (decal != null) return decal.nativeSpec(color, filter);
        final boolean mask = mBitmap.getConfig() == Bitmap.Config.ALPHA_8;  // has the paint's colour
        final int[] spec = filter != null ? filter.spec() : null;
        if (!mask && spec == null || mBitmap.isRecycled()) return nativeSpec();
        synchronized (mBitmap) {
            return spec(mBitmap.filtered(mask ? color | 0xff000000 : -1, spec, new Rect(0, 0, mBitmap.getWidth(), mBitmap.getHeight())));
        }
    }

    /** [3, tile, tile in y, m0..m5, filter, the host's bitmap in four pieces]: a float holds 16 bits of it for sure. */
    private float[] spec(long bitmap) {
        final float[] spec = new float[14];
        spec[0] = 3;
        spec[1] = tile(mTileX);
        spec[2] = tile(mTileY);
        putMatrix(spec);
        spec[9] = mFilterMode == FILTER_MODE_NEAREST ? 0 : 1;
        for (int i = 0; i < 4; i++) spec[10 + i] = bitmap >>> 48 - 16 * i & 0xffff;
        return spec;
    }
}
