package android.opengl;

public class EGLExt {
    public static final int EGL_CONTEXT_MAJOR_VERSION_KHR = 0x3098;
    public static final int EGL_CONTEXT_MINOR_VERSION_KHR = 0x30FB;
    public static final int EGL_CONTEXT_FLAGS_KHR = 0x30FC;
    public static final int EGL_OPENGL_ES3_BIT_KHR = 0x0040;
    public static final int EGL_RECORDABLE_ANDROID = 0x3142;

    public EGLExt() {}

    /** Frames are shown when they are posted. */
    public static boolean eglPresentationTimeANDROID(EGLDisplay display, EGLSurface surface, long time) {
        return true;
    }
}
