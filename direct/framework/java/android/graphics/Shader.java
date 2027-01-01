package android.graphics;

/** Base class for paint shaders. The renderer receives a packed description. */
public class Shader {
    public enum TileMode {
        CLAMP, REPEAT, MIRROR, DECAL
    }

    private Matrix mLocalMatrix;

    public Shader() {}

    public boolean getLocalMatrix(Matrix localM) {
        if (mLocalMatrix == null || mLocalMatrix.isIdentity()) return false;
        localM.set(mLocalMatrix);
        return true;
    }

    public void setLocalMatrix(Matrix localM) {
        mLocalMatrix = localM == null || localM.isIdentity() ? null : new Matrix(localM);
    }

    /** Hidden: [kind, tile, n, m0..m5, geometry..., colors, positions], or null (unsupported). */
    float[] nativeSpec() {
        return null;
    }

    /** Hidden: the same for a paint of this color and filter, which may be null. */
    float[] nativeSpec(int color, ColorFilter filter) {
        final float[] spec = nativeSpec();
        if (spec == null || filter == null) return spec;
        final int n = (int) spec[2], colors = spec.length - 2 * n;
        for (int i = colors; i < colors + n; i++) spec[i] = Float.intBitsToFloat(filter.filter(Float.floatToRawIntBits(spec[i])));
        return spec;
    }

    /** Hidden: whether the renderer cannot paint this one, so that Canvas draws a picture of what it paints. */
    boolean needsPicture() {
        return false;
    }

    /** Hidden: that picture, for these pixels of a canvas with this matrix, or null if there is nothing to paint. */
    Bitmap picture(Matrix matrix, int left, int top, int width, int height) {
        return null;
    }

    /** Hidden: the picture has been drawn. */
    void drawn(Bitmap picture) {
        picture.recycle();
    }

    /** DECAL is up to the shader: nothing at its edges, which goes on as with CLAMP. */
    static int tile(TileMode mode) {
        return mode == TileMode.REPEAT ? 1 : mode == TileMode.MIRROR ? 2 : 0;
    }

    final void putMatrix(float[] spec) {
        Matrix m = mLocalMatrix != null ? mLocalMatrix : new Matrix();
        spec[3] = m.m[Matrix.MSCALE_X];
        spec[4] = m.m[Matrix.MSKEW_Y];
        spec[5] = m.m[Matrix.MSKEW_X];
        spec[6] = m.m[Matrix.MSCALE_Y];
        spec[7] = m.m[Matrix.MTRANS_X];
        spec[8] = m.m[Matrix.MTRANS_Y];
    }

    static float[] gradientSpec(int kind, TileMode tile, float[] geometry, int[] colors, float[] positions) {
        int n = colors.length;
        if (tile == TileMode.DECAL) {
            final int[] c = new int[n + 2];  // the first and the last are empty
            final float[] p = new float[n + 2];
            for (int i = 0; i < n; i++) {
                c[i + 1] = colors[i];
                p[i + 1] = positions != null ? positions[i] : i / (n - 1f);
            }
            p[n + 1] = 1;
            colors = c;
            positions = p;
            n += 2;
        }
        float[] spec = new float[9 + geometry.length + 2 * n];
        spec[0] = kind;
        spec[1] = tile(tile);
        spec[2] = n;
        System.arraycopy(geometry, 0, spec, 9, geometry.length);
        int c = 9 + geometry.length;
        for (int i = 0; i < n; i++) {
            spec[c + i] = Float.intBitsToFloat(colors[i]);
            spec[c + n + i] = positions != null ? positions[i] : -1f;
        }
        return spec;
    }
}