package android.opengl;

import com.axrb.runtime.EglHost;
import com.axrb.runtime.GlHost;

/** EGL 1.4 and 1.5 on the host's OpenGL ES. Without one there is no display. */
public class EGL14 {
    public static final int EGL_ALPHA_SIZE = 0x3021;
    public static final int EGL_BAD_ACCESS = 0x3002;
    public static final int EGL_BAD_ALLOC = 0x3003;
    public static final int EGL_BAD_ATTRIBUTE = 0x3004;
    public static final int EGL_BAD_CONFIG = 0x3005;
    public static final int EGL_BAD_CONTEXT = 0x3006;
    public static final int EGL_BAD_CURRENT_SURFACE = 0x3007;
    public static final int EGL_BAD_DISPLAY = 0x3008;
    public static final int EGL_BAD_MATCH = 0x3009;
    public static final int EGL_BAD_NATIVE_PIXMAP = 0x300A;
    public static final int EGL_BAD_NATIVE_WINDOW = 0x300B;
    public static final int EGL_BAD_PARAMETER = 0x300C;
    public static final int EGL_BAD_SURFACE = 0x300D;
    public static final int EGL_BLUE_SIZE = 0x3022;
    public static final int EGL_BUFFER_SIZE = 0x3020;
    public static final int EGL_CONFIG_CAVEAT = 0x3027;
    public static final int EGL_CONFIG_ID = 0x3028;
    public static final int EGL_CORE_NATIVE_ENGINE = 0x305B;
    public static final int EGL_DEPTH_SIZE = 0x3025;
    public static final int EGL_DRAW = 0x3059;
    public static final int EGL_EXTENSIONS = 0x3055;
    public static final int EGL_FALSE = 0;
    public static final int EGL_GREEN_SIZE = 0x3023;
    public static final int EGL_HEIGHT = 0x3056;
    public static final int EGL_LARGEST_PBUFFER = 0x3058;
    public static final int EGL_LEVEL = 0x3029;
    public static final int EGL_MAX_PBUFFER_HEIGHT = 0x302A;
    public static final int EGL_MAX_PBUFFER_PIXELS = 0x302B;
    public static final int EGL_MAX_PBUFFER_WIDTH = 0x302C;
    public static final int EGL_NATIVE_RENDERABLE = 0x302D;
    public static final int EGL_NATIVE_VISUAL_ID = 0x302E;
    public static final int EGL_NATIVE_VISUAL_TYPE = 0x302F;
    public static final int EGL_NONE = 0x3038;
    public static final int EGL_NON_CONFORMANT_CONFIG = 0x3051;
    public static final int EGL_NOT_INITIALIZED = 0x3001;
    public static final int EGL_PBUFFER_BIT = 0x0001;
    public static final int EGL_PIXMAP_BIT = 0x0002;
    public static final int EGL_READ = 0x305A;
    public static final int EGL_RED_SIZE = 0x3024;
    public static final int EGL_SAMPLES = 0x3031;
    public static final int EGL_SAMPLE_BUFFERS = 0x3032;
    public static final int EGL_SLOW_CONFIG = 0x3050;
    public static final int EGL_STENCIL_SIZE = 0x3026;
    public static final int EGL_SUCCESS = 0x3000;
    public static final int EGL_SURFACE_TYPE = 0x3033;
    public static final int EGL_TRANSPARENT_BLUE_VALUE = 0x3035;
    public static final int EGL_TRANSPARENT_GREEN_VALUE = 0x3036;
    public static final int EGL_TRANSPARENT_RED_VALUE = 0x3037;
    public static final int EGL_TRANSPARENT_RGB = 0x3052;
    public static final int EGL_TRANSPARENT_TYPE = 0x3034;
    public static final int EGL_TRUE = 1;
    public static final int EGL_VENDOR = 0x3053;
    public static final int EGL_VERSION = 0x3054;
    public static final int EGL_WIDTH = 0x3057;
    public static final int EGL_WINDOW_BIT = 0x0004;
    public static final int EGL_BACK_BUFFER = 0x3084;
    public static final int EGL_BIND_TO_TEXTURE_RGB = 0x3039;
    public static final int EGL_BIND_TO_TEXTURE_RGBA = 0x303A;
    public static final int EGL_CONTEXT_LOST = 0x300E;
    public static final int EGL_MIN_SWAP_INTERVAL = 0x303B;
    public static final int EGL_MAX_SWAP_INTERVAL = 0x303C;
    public static final int EGL_MIPMAP_TEXTURE = 0x3082;
    public static final int EGL_MIPMAP_LEVEL = 0x3083;
    public static final int EGL_NO_TEXTURE = 0x305C;
    public static final int EGL_TEXTURE_2D = 0x305F;
    public static final int EGL_TEXTURE_FORMAT = 0x3080;
    public static final int EGL_TEXTURE_RGB = 0x305D;
    public static final int EGL_TEXTURE_RGBA = 0x305E;
    public static final int EGL_TEXTURE_TARGET = 0x3081;
    public static final int EGL_ALPHA_FORMAT = 0x3088;
    public static final int EGL_ALPHA_FORMAT_NONPRE = 0x308B;
    public static final int EGL_ALPHA_FORMAT_PRE = 0x308C;
    public static final int EGL_ALPHA_MASK_SIZE = 0x303E;
    public static final int EGL_BUFFER_PRESERVED = 0x3094;
    public static final int EGL_BUFFER_DESTROYED = 0x3095;
    public static final int EGL_CLIENT_APIS = 0x308D;
    public static final int EGL_COLORSPACE = 0x3087;
    public static final int EGL_COLORSPACE_sRGB = 0x3089;
    public static final int EGL_COLORSPACE_LINEAR = 0x308A;
    public static final int EGL_COLOR_BUFFER_TYPE = 0x303F;
    public static final int EGL_CONTEXT_CLIENT_TYPE = 0x3097;
    public static final int EGL_DISPLAY_SCALING = 10000;
    public static final int EGL_HORIZONTAL_RESOLUTION = 0x3090;
    public static final int EGL_LUMINANCE_BUFFER = 0x308F;
    public static final int EGL_LUMINANCE_SIZE = 0x303D;
    public static final int EGL_OPENGL_ES_BIT = 0x0001;
    public static final int EGL_OPENVG_BIT = 0x0002;
    public static final int EGL_OPENGL_ES_API = 0x30A0;
    public static final int EGL_OPENVG_API = 0x30A1;
    public static final int EGL_OPENVG_IMAGE = 0x3096;
    public static final int EGL_PIXEL_ASPECT_RATIO = 0x3092;
    public static final int EGL_RENDERABLE_TYPE = 0x3040;
    public static final int EGL_RENDER_BUFFER = 0x3086;
    public static final int EGL_RGB_BUFFER = 0x308E;
    public static final int EGL_SINGLE_BUFFER = 0x3085;
    public static final int EGL_SWAP_BEHAVIOR = 0x3093;
    public static final int EGL_VERTICAL_RESOLUTION = 0x3091;
    public static final int EGL_CONFORMANT = 0x3042;
    public static final int EGL_CONTEXT_CLIENT_VERSION = 0x3098;
    public static final int EGL_MATCH_NATIVE_PIXMAP = 0x3041;
    public static final int EGL_OPENGL_ES2_BIT = 0x0004;
    public static final int EGL_VG_ALPHA_FORMAT = 0x3088;
    public static final int EGL_VG_ALPHA_FORMAT_NONPRE = 0x308B;
    public static final int EGL_VG_ALPHA_FORMAT_PRE = 0x308C;
    public static final int EGL_VG_ALPHA_FORMAT_PRE_BIT = 0x0040;
    public static final int EGL_VG_COLORSPACE = 0x3087;
    public static final int EGL_VG_COLORSPACE_sRGB = 0x3089;
    public static final int EGL_VG_COLORSPACE_LINEAR = 0x308A;
    public static final int EGL_VG_COLORSPACE_LINEAR_BIT = 0x0020;
    public static final int EGL_MULTISAMPLE_RESOLVE_BOX_BIT = 0x0200;
    public static final int EGL_MULTISAMPLE_RESOLVE = 0x3099;
    public static final int EGL_MULTISAMPLE_RESOLVE_DEFAULT = 0x309A;
    public static final int EGL_MULTISAMPLE_RESOLVE_BOX = 0x309B;
    public static final int EGL_OPENGL_API = 0x30A2;
    public static final int EGL_OPENGL_BIT = 0x0008;
    public static final int EGL_SWAP_BEHAVIOR_PRESERVED_BIT = 0x0400;
    public static final int EGL_CONTEXT_MAJOR_VERSION = 0x3098;
    public static final int EGL_CONTEXT_MINOR_VERSION = 0x30FB;
    public static final int EGL_CONTEXT_OPENGL_PROFILE_MASK = 0x30FD;
    public static final int EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY = 0x31BD;
    public static final int EGL_NO_RESET_NOTIFICATION = 0x31BE;
    public static final int EGL_LOSE_CONTEXT_ON_RESET = 0x31BF;
    public static final int EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT = 0x00000001;
    public static final int EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT = 0x00000002;
    public static final int EGL_CONTEXT_OPENGL_DEBUG = 0x31B0;
    public static final int EGL_CONTEXT_OPENGL_FORWARD_COMPATIBLE = 0x31B1;
    public static final int EGL_CONTEXT_OPENGL_ROBUST_ACCESS = 0x31B2;
    public static final int EGL_OPENGL_ES3_BIT = 0x00000040;
    public static final int EGL_CL_EVENT_HANDLE = 0x309C;
    public static final int EGL_SYNC_CL_EVENT = 0x30FE;
    public static final int EGL_SYNC_CL_EVENT_COMPLETE = 0x30FF;
    public static final int EGL_SYNC_PRIOR_COMMANDS_COMPLETE = 0x30F0;
    public static final int EGL_SYNC_TYPE = 0x30F7;
    public static final int EGL_SYNC_STATUS = 0x30F1;
    public static final int EGL_SYNC_CONDITION = 0x30F8;
    public static final int EGL_SIGNALED = 0x30F2;
    public static final int EGL_UNSIGNALED = 0x30F3;
    public static final int EGL_SYNC_FLUSH_COMMANDS_BIT = 0x0001;
    public static final int EGL_TIMEOUT_EXPIRED = 0x30F5;
    public static final int EGL_CONDITION_SATISFIED = 0x30F6;
    public static final int EGL_SYNC_FENCE = 0x30F9;
    public static final int EGL_GL_COLORSPACE = 0x309D;
    public static final int EGL_GL_COLORSPACE_SRGB = 0x3089;
    public static final int EGL_GL_COLORSPACE_LINEAR = 0x308A;
    public static final int EGL_GL_RENDERBUFFER = 0x30B9;
    public static final int EGL_GL_TEXTURE_2D = 0x30B1;
    public static final int EGL_GL_TEXTURE_LEVEL = 0x30BC;
    public static final int EGL_GL_TEXTURE_3D = 0x30B2;
    public static final int EGL_GL_TEXTURE_ZOFFSET = 0x30BD;
    public static final int EGL_GL_TEXTURE_CUBE_MAP_POSITIVE_X = 0x30B3;
    public static final int EGL_GL_TEXTURE_CUBE_MAP_NEGATIVE_X = 0x30B4;
    public static final int EGL_GL_TEXTURE_CUBE_MAP_POSITIVE_Y = 0x30B5;
    public static final int EGL_GL_TEXTURE_CUBE_MAP_NEGATIVE_Y = 0x30B6;
    public static final int EGL_GL_TEXTURE_CUBE_MAP_POSITIVE_Z = 0x30B7;
    public static final int EGL_GL_TEXTURE_CUBE_MAP_NEGATIVE_Z = 0x30B8;
    public static final int EGL_IMAGE_PRESERVED = 0x30D2;
    public static final int EGL_DEFAULT_DISPLAY = 0;
    public static final int EGL_DONT_CARE = -1;

    public static final EGLContext EGL_NO_CONTEXT = new EGLContext(0);
    public static final EGLDisplay EGL_NO_DISPLAY = new EGLDisplay(0);
    public static final EGLSurface EGL_NO_SURFACE = new EGLSurface(0);

    public EGL14() {}

    private static long of(EGLObjectHandle handle) {
        return handle == null ? 0 : handle.getNativeHandle();
    }

    private static EGLSurface surface(long handle) {
        return handle == 0 ? EGL_NO_SURFACE : new EGLSurface(handle);
    }

    private static EGLContext context(long handle) {
        return handle == 0 ? EGL_NO_CONTEXT : new EGLContext(handle);
    }

    public static int eglGetError() {
        return (int) GlHost.call(C.eglGetError, 0, 0, 0, 0);
    }

    public static EGLDisplay eglGetDisplay(int displayId) {
        final long display = GlHost.call(C.eglGetDisplay, displayId, 0, 0, 0);
        return display == 0 ? EGL_NO_DISPLAY : new EGLDisplay(display);
    }

    public static boolean eglInitialize(EGLDisplay dpy, int[] major, int majorOffset, int[] minor, int minorOffset) {
        final long a = GlHost.put(major, majorOffset), b = GlHost.put(minor, minorOffset);
        final boolean ok = EglHost.ok(GlHost.call(C.eglInitialize, of(dpy), a, b, 0));
        GlHost.get(a, major, majorOffset);
        GlHost.get(b, minor, minorOffset);
        GlHost.done();
        return ok;
    }

    public static boolean eglTerminate(EGLDisplay dpy) {
        return EglHost.ok(GlHost.call(C.eglTerminate, of(dpy), 0, 0, 0));
    }

    public static String eglQueryString(EGLDisplay dpy, int name) {
        return GlHost.string(GlHost.call(C.eglQueryString, of(dpy), name, 0, 0));
    }

    public static boolean eglGetConfigs(EGLDisplay dpy, EGLConfig[] configs, int configsOffset, int configSize,
            int[] numConfig, int numConfigOffset) {
        return eglChooseConfig(dpy, new int[] {EGL_NONE}, 0, configs, configsOffset, configSize, numConfig, numConfigOffset);
    }

    public static boolean eglChooseConfig(EGLDisplay dpy, int[] attribList, int attribListOffset, EGLConfig[] configs,
            int configsOffset, int configSize, int[] numConfig, int numConfigOffset) {
        final long[] handles = configs == null ? null : new long[configSize];
        if (!EglHost.chooseConfig(C.eglChooseConfig, of(dpy), attribList, attribListOffset, handles, configSize, numConfig,
                numConfigOffset)) {
            return false;
        }
        for (int i = 0; handles != null && i < configSize; i++) {
            if (handles[i] != 0) configs[configsOffset + i] = new EGLConfig(handles[i]);
        }
        return true;
    }

    public static boolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config, int attribute, int[] value, int offset) {
        return EglHost.query(C.eglGetConfigAttrib, of(dpy), of(config), attribute, value, offset);
    }

    public static EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext shareContext,
            int[] attribList, int offset) {
        final long context = GlHost.call(C.eglCreateContext, of(dpy), of(config), of(shareContext),
                GlHost.put(attribList, offset));
        GlHost.done();
        return context(context);
    }

    public static boolean eglDestroyContext(EGLDisplay dpy, EGLContext ctx) {
        return EglHost.ok(GlHost.call(C.eglDestroyContext, of(dpy), of(ctx), 0, 0));
    }

    public static EGLSurface eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig config, int[] attribList, int offset) {
        final long surface = GlHost.call(C.eglCreatePbufferSurface, of(dpy), of(config), GlHost.put(attribList, offset), 0);
        GlHost.done();
        return surface(surface);
    }

    public static EGLSurface eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config, Object win, int[] attribList,
            int offset) {
        return surface(EglHost.createWindowSurface(of(dpy), of(config), win, attribList, offset));
    }

    public static boolean eglDestroySurface(EGLDisplay dpy, EGLSurface surface) {
        return EglHost.destroySurface(of(dpy), of(surface));
    }

    public static boolean eglQuerySurface(EGLDisplay dpy, EGLSurface surface, int attribute, int[] value, int offset) {
        return EglHost.query(C.eglQuerySurface, of(dpy), of(surface), attribute, value, offset);
    }

    public static boolean eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surface, int attribute, int value) {
        return EglHost.ok(GlHost.call(C.eglSurfaceAttrib, of(dpy), of(surface), attribute, value));
    }

    public static boolean eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx) {
        return EglHost.ok(GlHost.call(C.eglMakeCurrent, of(dpy), of(draw), of(read), of(ctx)));
    }

    public static boolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
        return EglHost.ok(GlHost.call(C.eglSwapBuffers, of(dpy), of(surface), 0, 0));
    }

    public static boolean eglSwapInterval(EGLDisplay dpy, int interval) {
        return EglHost.ok(GlHost.call(C.eglSwapInterval, of(dpy), interval, 0, 0));
    }

    public static boolean eglQueryContext(EGLDisplay dpy, EGLContext ctx, int attribute, int[] value, int offset) {
        return EglHost.query(C.eglQueryContext, of(dpy), of(ctx), attribute, value, offset);
    }

    public static EGLContext eglGetCurrentContext() {
        return context(GlHost.call(C.eglGetCurrentContext, 0, 0, 0, 0));
    }

    public static EGLDisplay eglGetCurrentDisplay() {
        final long display = GlHost.call(C.eglGetCurrentDisplay, 0, 0, 0, 0);
        return display == 0 ? EGL_NO_DISPLAY : new EGLDisplay(display);
    }

    public static EGLSurface eglGetCurrentSurface(int readdraw) {
        return surface(GlHost.call(C.eglGetCurrentSurface, readdraw, 0, 0, 0));
    }

    public static boolean eglBindAPI(int api) {
        return EglHost.ok(GlHost.call(C.eglBindAPI, api, 0, 0, 0));
    }

    public static int eglQueryAPI() {
        return (int) GlHost.call(C.eglQueryAPI, 0, 0, 0, 0);
    }

    public static boolean eglWaitClient() {
        return EglHost.ok(GlHost.call(C.eglWaitClient, 0, 0, 0, 0));
    }

    public static boolean eglWaitGL() {
        return EglHost.ok(GlHost.call(C.eglWaitGL, 0, 0, 0, 0));
    }

    public static boolean eglWaitNative(int engine) {
        return EglHost.ok(GlHost.call(C.eglWaitNative, engine, 0, 0, 0));
    }

    public static boolean eglReleaseThread() {
        return EglHost.ok(GlHost.call(C.eglReleaseThread, 0, 0, 0, 0));
    }

    private static final class C {
        static final int eglBindAPI = GlHost.find("eglBindAPI");
        static final int eglChooseConfig = GlHost.find("eglChooseConfig");
        static final int eglCreateContext = GlHost.find("eglCreateContext");
        static final int eglCreatePbufferSurface = GlHost.find("eglCreatePbufferSurface");
        static final int eglDestroyContext = GlHost.find("eglDestroyContext");
        static final int eglGetConfigAttrib = GlHost.find("eglGetConfigAttrib");
        static final int eglGetCurrentContext = GlHost.find("eglGetCurrentContext");
        static final int eglGetCurrentDisplay = GlHost.find("eglGetCurrentDisplay");
        static final int eglGetCurrentSurface = GlHost.find("eglGetCurrentSurface");
        static final int eglGetDisplay = GlHost.find("eglGetDisplay");
        static final int eglGetError = GlHost.find("eglGetError");
        static final int eglInitialize = GlHost.find("eglInitialize");
        static final int eglMakeCurrent = GlHost.find("eglMakeCurrent");
        static final int eglQueryAPI = GlHost.find("eglQueryAPI");
        static final int eglQueryContext = GlHost.find("eglQueryContext");
        static final int eglQueryString = GlHost.find("eglQueryString");
        static final int eglQuerySurface = GlHost.find("eglQuerySurface");
        static final int eglReleaseThread = GlHost.find("eglReleaseThread");
        static final int eglSurfaceAttrib = GlHost.find("eglSurfaceAttrib");
        static final int eglSwapBuffers = GlHost.find("eglSwapBuffers");
        static final int eglSwapInterval = GlHost.find("eglSwapInterval");
        static final int eglTerminate = GlHost.find("eglTerminate");
        static final int eglWaitClient = GlHost.find("eglWaitClient");
        static final int eglWaitGL = GlHost.find("eglWaitGL");
        static final int eglWaitNative = GlHost.find("eglWaitNative");
    }
}
