package android.opengl;

public class GLException extends RuntimeException {
    private final int mError;

    public GLException(int error) {
        this(error, GLU.gluErrorString(error));
    }

    public GLException(int error, String string) {
        super(string);
        mError = error;
    }

    int getError() {
        return mError;
    }
}
