package android.opengl;

/** 4x4 column-major matrices in float arrays. */
public class Matrix {
    /** @deprecated all methods are static */
    @Deprecated
    public Matrix() {}

    private static void check(float[] a, int offset, int length, String name) {
        if (a == null) throw new IllegalArgumentException(name + " == null");
        if (offset < 0) throw new IllegalArgumentException(name + "Offset < 0");
        if (a.length - offset < length) throw new IllegalArgumentException(name + ".length < offset + " + length);
    }

    public static void multiplyMM(float[] result, int resultOffset, float[] lhs, int lhsOffset, float[] rhs, int rhsOffset) {
        check(result, resultOffset, 16, "result");
        check(lhs, lhsOffset, 16, "lhs");
        check(rhs, rhsOffset, 16, "rhs");
        final float[] out = new float[16];  // the result may be an operand
        for (int column = 0; column < 4; column++) {
            for (int row = 0; row < 4; row++) {
                float sum = 0;
                for (int k = 0; k < 4; k++) sum += lhs[lhsOffset + 4 * k + row] * rhs[rhsOffset + 4 * column + k];
                out[4 * column + row] = sum;
            }
        }
        System.arraycopy(out, 0, result, resultOffset, 16);
    }

    public static void multiplyMV(float[] resultVec, int resultVecOffset, float[] lhsMat, int lhsMatOffset, float[] rhsVec,
            int rhsVecOffset) {
        check(resultVec, resultVecOffset, 4, "resultVec");
        check(lhsMat, lhsMatOffset, 16, "lhsMat");
        check(rhsVec, rhsVecOffset, 4, "rhsVec");
        final float[] v = {rhsVec[rhsVecOffset], rhsVec[rhsVecOffset + 1], rhsVec[rhsVecOffset + 2], rhsVec[rhsVecOffset + 3]};
        for (int row = 0; row < 4; row++) {
            float sum = 0;
            for (int k = 0; k < 4; k++) sum += lhsMat[lhsMatOffset + 4 * k + row] * v[k];
            resultVec[resultVecOffset + row] = sum;
        }
    }

    public static void transposeM(float[] mTrans, int mTransOffset, float[] m, int mOffset) {
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 4; j++) mTrans[mTransOffset + 4 * j + i] = m[mOffset + 4 * i + j];
        }
    }

    public static boolean invertM(float[] mInv, int mInvOffset, float[] m, int mOffset) {
        // Gauss-Jordan elimination with row pivots.
        final double[][] a = new double[4][8];
        for (int row = 0; row < 4; row++) {
            for (int column = 0; column < 4; column++) a[row][column] = m[mOffset + 4 * column + row];
            a[row][4 + row] = 1;
        }
        for (int column = 0; column < 4; column++) {
            int pivot = column;
            for (int row = column + 1; row < 4; row++) {
                if (Math.abs(a[row][column]) > Math.abs(a[pivot][column])) pivot = row;
            }
            if (a[pivot][column] == 0) return false;
            final double[] swap = a[pivot];
            a[pivot] = a[column];
            a[column] = swap;
            final double scale = 1 / swap[column];
            for (int i = 0; i < 8; i++) swap[i] *= scale;
            for (int row = 0; row < 4; row++) {
                final double factor = a[row][column];
                if (row == column || factor == 0) continue;
                for (int i = 0; i < 8; i++) a[row][i] -= factor * swap[i];
            }
        }
        for (int row = 0; row < 4; row++) {
            for (int column = 0; column < 4; column++) mInv[mInvOffset + 4 * column + row] = (float) a[row][4 + column];
        }
        return true;
    }

    public static void orthoM(float[] m, int mOffset, float left, float right, float bottom, float top, float near, float far) {
        if (left == right) throw new IllegalArgumentException("left == right");
        if (bottom == top) throw new IllegalArgumentException("bottom == top");
        if (near == far) throw new IllegalArgumentException("near == far");
        java.util.Arrays.fill(m, mOffset, mOffset + 16, 0);
        m[mOffset] = 2 / (right - left);
        m[mOffset + 5] = 2 / (top - bottom);
        m[mOffset + 10] = -2 / (far - near);
        m[mOffset + 12] = -(right + left) / (right - left);
        m[mOffset + 13] = -(top + bottom) / (top - bottom);
        m[mOffset + 14] = -(far + near) / (far - near);
        m[mOffset + 15] = 1;
    }

    public static void frustumM(float[] m, int offset, float left, float right, float bottom, float top, float near, float far) {
        if (left == right) throw new IllegalArgumentException("left == right");
        if (top == bottom) throw new IllegalArgumentException("top == bottom");
        if (near == far) throw new IllegalArgumentException("near == far");
        if (near <= 0) throw new IllegalArgumentException("near <= 0.0f");
        if (far <= 0) throw new IllegalArgumentException("far <= 0.0f");
        java.util.Arrays.fill(m, offset, offset + 16, 0);
        m[offset] = 2 * near / (right - left);
        m[offset + 5] = 2 * near / (top - bottom);
        m[offset + 8] = (right + left) / (right - left);
        m[offset + 9] = (top + bottom) / (top - bottom);
        m[offset + 10] = (far + near) / (near - far);
        m[offset + 11] = -1;
        m[offset + 14] = 2 * far * near / (near - far);
    }

    public static void perspectiveM(float[] m, int offset, float fovy, float aspect, float zNear, float zFar) {
        final float f = 1 / (float) Math.tan(fovy * (Math.PI / 360));
        java.util.Arrays.fill(m, offset, offset + 16, 0);
        m[offset] = f / aspect;
        m[offset + 5] = f;
        m[offset + 10] = (zFar + zNear) / (zNear - zFar);
        m[offset + 11] = -1;
        m[offset + 14] = 2 * zFar * zNear / (zNear - zFar);
    }

    public static float length(float x, float y, float z) {
        return (float) Math.sqrt(x * x + y * y + z * z);
    }

    public static void setIdentityM(float[] sm, int smOffset) {
        for (int i = 0; i < 16; i++) sm[smOffset + i] = i % 5 == 0 ? 1 : 0;
    }

    public static void scaleM(float[] sm, int smOffset, float[] m, int mOffset, float x, float y, float z) {
        for (int i = 0; i < 4; i++) {
            sm[smOffset + i] = m[mOffset + i] * x;
            sm[smOffset + 4 + i] = m[mOffset + 4 + i] * y;
            sm[smOffset + 8 + i] = m[mOffset + 8 + i] * z;
            sm[smOffset + 12 + i] = m[mOffset + 12 + i];
        }
    }

    public static void scaleM(float[] m, int mOffset, float x, float y, float z) {
        scaleM(m, mOffset, m, mOffset, x, y, z);
    }

    public static void translateM(float[] tm, int tmOffset, float[] m, int mOffset, float x, float y, float z) {
        for (int i = 0; i < 12; i++) tm[tmOffset + i] = m[mOffset + i];
        for (int i = 0; i < 4; i++) {
            tm[tmOffset + 12 + i] = m[mOffset + i] * x + m[mOffset + 4 + i] * y + m[mOffset + 8 + i] * z + m[mOffset + 12 + i];
        }
    }

    public static void translateM(float[] m, int mOffset, float x, float y, float z) {
        for (int i = 0; i < 4; i++) {
            m[mOffset + 12 + i] += m[mOffset + i] * x + m[mOffset + 4 + i] * y + m[mOffset + 8 + i] * z;
        }
    }

    public static void rotateM(float[] rm, int rmOffset, float[] m, int mOffset, float a, float x, float y, float z) {
        final float[] rotation = new float[16];
        setRotateM(rotation, 0, a, x, y, z);
        multiplyMM(rm, rmOffset, m, mOffset, rotation, 0);
    }

    public static void rotateM(float[] m, int mOffset, float a, float x, float y, float z) {
        rotateM(m, mOffset, m, mOffset, a, x, y, z);
    }

    /** `a` in degrees around the axis (x, y, z), which need not be a unit vector. */
    public static void setRotateM(float[] rm, int rmOffset, float a, float x, float y, float z) {
        final double radians = Math.toRadians(a);
        final float s = (float) Math.sin(radians), c = (float) Math.cos(radians), nc = 1 - c;
        final float length = length(x, y, z);
        if (length != 1 && length != 0) {
            x /= length;
            y /= length;
            z /= length;
        }
        setIdentityM(rm, rmOffset);
        rm[rmOffset] = x * x * nc + c;
        rm[rmOffset + 1] = y * x * nc + z * s;
        rm[rmOffset + 2] = x * z * nc - y * s;
        rm[rmOffset + 4] = x * y * nc - z * s;
        rm[rmOffset + 5] = y * y * nc + c;
        rm[rmOffset + 6] = y * z * nc + x * s;
        rm[rmOffset + 8] = x * z * nc + y * s;
        rm[rmOffset + 9] = y * z * nc - x * s;
        rm[rmOffset + 10] = z * z * nc + c;
    }

    @Deprecated
    public static void setRotateEulerM(float[] rm, int rmOffset, float x, float y, float z) {
        euler(rm, rmOffset, x, y, z, -1);
    }

    public static void setRotateEulerM2(float[] rm, int rmOffset, float x, float y, float z) {
        euler(rm, rmOffset, x, y, z, 1);
    }

    /** The first form has a wrong sign in one element, which apps count on. */
    private static void euler(float[] rm, int rmOffset, float x, float y, float z, int sign) {
        check(rm, rmOffset, 16, "rm");
        final float cx = (float) Math.cos(Math.toRadians(x)), sx = (float) Math.sin(Math.toRadians(x));
        final float cy = (float) Math.cos(Math.toRadians(y)), sy = (float) Math.sin(Math.toRadians(y));
        final float cz = (float) Math.cos(Math.toRadians(z)), sz = (float) Math.sin(Math.toRadians(z));
        setIdentityM(rm, rmOffset);
        rm[rmOffset] = cy * cz;
        rm[rmOffset + 1] = -cy * sz;
        rm[rmOffset + 2] = sy;
        rm[rmOffset + 4] = sign * sx * sy * cz + cx * sz;
        rm[rmOffset + 5] = -sign * sx * sy * sz + cx * cz;
        rm[rmOffset + 6] = -sx * cy;
        rm[rmOffset + 8] = -cx * sy * cz + sx * sz;
        rm[rmOffset + 9] = cx * sy * sz + sx * cz;
        rm[rmOffset + 10] = cx * cy;
    }

    public static void setLookAtM(float[] rm, int rmOffset, float eyeX, float eyeY, float eyeZ, float centerX, float centerY,
            float centerZ, float upX, float upY, float upZ) {
        float fx = centerX - eyeX, fy = centerY - eyeY, fz = centerZ - eyeZ;
        final float f = 1 / length(fx, fy, fz);
        fx *= f;
        fy *= f;
        fz *= f;
        float sx = fy * upZ - fz * upY, sy = fz * upX - fx * upZ, sz = fx * upY - fy * upX;
        final float s = 1 / length(sx, sy, sz);
        sx *= s;
        sy *= s;
        sz *= s;
        rm[rmOffset] = sx;
        rm[rmOffset + 1] = sy * fz - sz * fy;
        rm[rmOffset + 2] = -fx;
        rm[rmOffset + 3] = 0;
        rm[rmOffset + 4] = sy;
        rm[rmOffset + 5] = sz * fx - sx * fz;
        rm[rmOffset + 6] = -fy;
        rm[rmOffset + 7] = 0;
        rm[rmOffset + 8] = sz;
        rm[rmOffset + 9] = sx * fy - sy * fx;
        rm[rmOffset + 10] = -fz;
        rm[rmOffset + 11] = 0;
        rm[rmOffset + 12] = 0;
        rm[rmOffset + 13] = 0;
        rm[rmOffset + 14] = 0;
        rm[rmOffset + 15] = 1;
        translateM(rm, rmOffset, -eyeX, -eyeY, -eyeZ);
    }
}
