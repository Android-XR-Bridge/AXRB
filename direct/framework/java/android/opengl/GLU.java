package android.opengl;

import javax.microedition.khronos.opengles.GL10;

public class GLU {
    public GLU() {}

    /** Null for a code that is no error. */
    public static String gluErrorString(int error) {
        switch (error) {
            case GLES20.GL_NO_ERROR:
                return "no error";
            case GLES20.GL_INVALID_ENUM:
                return "invalid enum";
            case GLES20.GL_INVALID_VALUE:
                return "invalid value";
            case GLES20.GL_INVALID_OPERATION:
                return "invalid operation";
            case GLES10.GL_STACK_OVERFLOW:
                return "stack overflow";
            case GLES10.GL_STACK_UNDERFLOW:
                return "stack underflow";
            case GLES20.GL_OUT_OF_MEMORY:
                return "out of memory";
            default:
                return null;
        }
    }

    public static void gluLookAt(GL10 gl, float eyeX, float eyeY, float eyeZ, float centerX, float centerY, float centerZ,
            float upX, float upY, float upZ) {
        final float[] m = new float[16];
        Matrix.setLookAtM(m, 0, eyeX, eyeY, eyeZ, centerX, centerY, centerZ, upX, upY, upZ);
        gl.glMultMatrixf(m, 0);
    }

    public static void gluOrtho2D(GL10 gl, float left, float right, float bottom, float top) {
        gl.glOrthof(left, right, bottom, top, -1, 1);
    }

    public static void gluPerspective(GL10 gl, float fovy, float aspect, float zNear, float zFar) {
        final float top = zNear * (float) Math.tan(fovy * (Math.PI / 360));
        gl.glFrustumf(-top * aspect, top * aspect, -top, top, zNear, zFar);
    }

    public static int gluProject(float objX, float objY, float objZ, float[] model, int modelOffset, float[] project,
            int projectOffset, int[] view, int viewOffset, float[] win, int winOffset) {
        final float[] m = new float[16], v = {objX, objY, objZ, 1};
        Matrix.multiplyMM(m, 0, project, projectOffset, model, modelOffset);
        Matrix.multiplyMV(v, 0, m, 0, v, 0);
        if (v[3] == 0) return GLES10.GL_FALSE;
        win[winOffset] = view[viewOffset] + view[viewOffset + 2] * (v[0] / v[3] + 1) / 2;
        win[winOffset + 1] = view[viewOffset + 1] + view[viewOffset + 3] * (v[1] / v[3] + 1) / 2;
        win[winOffset + 2] = (v[2] / v[3] + 1) / 2;
        return GLES10.GL_TRUE;
    }

    /** As Android's: `obj` gets four homogeneous coordinates. */
    public static int gluUnProject(float winX, float winY, float winZ, float[] model, int modelOffset, float[] project,
            int projectOffset, int[] view, int viewOffset, float[] obj, int objOffset) {
        final float[] m = new float[16];
        Matrix.multiplyMM(m, 0, project, projectOffset, model, modelOffset);
        if (!Matrix.invertM(m, 0, m, 0)) return GLES10.GL_FALSE;
        final float[] v = {2 * (winX - view[viewOffset]) / view[viewOffset + 2] - 1,
                2 * (winY - view[viewOffset + 1]) / view[viewOffset + 3] - 1, 2 * winZ - 1, 1};
        Matrix.multiplyMV(obj, objOffset, m, 0, v, 0);
        return GLES10.GL_TRUE;
    }
}
