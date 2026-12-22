package com.axrb.runtime;

import javax.microedition.khronos.egl.EGL11;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.egl.EGLContext;
import javax.microedition.khronos.egl.EGLDisplay;
import javax.microedition.khronos.egl.EGLSurface;
import javax.microedition.khronos.opengles.GL;

/** The older Java API of EGL, on the same host functions as EGL14. */
public final class Egl10 implements EGL11 {
    private static final class Display extends EGLDisplay {
        final long handle;

        Display(long handle) {
            this.handle = handle;
        }

        @Override
        public boolean equals(Object o) {
            return o instanceof Display && ((Display) o).handle == handle;
        }

        @Override
        public int hashCode() {
            return Long.hashCode(handle);
        }
    }

    private static final class Config extends EGLConfig {
        final long handle;

        Config(long handle) {
            this.handle = handle;
        }

        @Override
        public boolean equals(Object o) {
            return o instanceof Config && ((Config) o).handle == handle;
        }

        @Override
        public int hashCode() {
            return Long.hashCode(handle);
        }
    }

    private static final class WindowSurface extends EGLSurface {
        final long handle;

        WindowSurface(long handle) {
            this.handle = handle;
        }

        @Override
        public boolean equals(Object o) {
            return o instanceof WindowSurface && ((WindowSurface) o).handle == handle;
        }

        @Override
        public int hashCode() {
            return Long.hashCode(handle);
        }
    }

    private static final class Context extends EGLContext {
        final long handle;
        private GL mGl;

        Context(long handle) {
            this.handle = handle;
        }

        @Override
        public synchronized GL getGL() {
            if (mGl == null) mGl = new GlesInterface();
            return mGl;
        }

        @Override
        public boolean equals(Object o) {
            return o instanceof Context && ((Context) o).handle == handle;
        }

        @Override
        public int hashCode() {
            return Long.hashCode(handle);
        }
    }

    public static final EGLDisplay NO_DISPLAY = new Display(0);
    public static final EGLContext NO_CONTEXT = new Context(0);
    public static final EGLSurface NO_SURFACE = new WindowSurface(0);
    public static final Egl10 INSTANCE = new Egl10();

    private Egl10() {}

    private static long of(EGLDisplay d) {
        return d == null ? 0 : ((Display) d).handle;
    }

    private static long of(EGLConfig c) {
        return c == null ? 0 : ((Config) c).handle;
    }

    private static long of(EGLSurface s) {
        return s == null ? 0 : ((WindowSurface) s).handle;
    }

    private static long of(EGLContext c) {
        return c == null ? 0 : ((Context) c).handle;
    }

    private static EGLSurface surface(long handle) {
        return handle == 0 ? NO_SURFACE : new WindowSurface(handle);
    }

    @Override
    public boolean eglChooseConfig(EGLDisplay display, int[] attrib_list, EGLConfig[] configs, int config_size, int[] num_config) {
        final long[] handles = configs == null ? null : new long[config_size];
        if (!EglHost.chooseConfig(C.eglChooseConfig, of(display), attrib_list, 0, handles, config_size, num_config, 0)) return false;
        for (int i = 0; handles != null && i < config_size; i++) {
            if (handles[i] != 0) configs[i] = new Config(handles[i]);
        }
        return true;
    }

    @Override
    public boolean eglGetConfigs(EGLDisplay display, EGLConfig[] configs, int config_size, int[] num_config) {
        return eglChooseConfig(display, new int[] {EGL_NONE}, configs, config_size, num_config);
    }

    @Override
    public boolean eglCopyBuffers(EGLDisplay display, EGLSurface surface, Object native_pixmap) {
        return false;
    }

    @Override
    public EGLContext eglCreateContext(EGLDisplay display, EGLConfig config, EGLContext share_context, int[] attrib_list) {
        final long context = GlHost.call(C.eglCreateContext, of(display), of(config), of(share_context), GlHost.put(attrib_list, 0));
        GlHost.done();
        return context == 0 ? NO_CONTEXT : new Context(context);
    }

    @Override
    public EGLSurface eglCreatePbufferSurface(EGLDisplay display, EGLConfig config, int[] attrib_list) {
        final long surface = GlHost.call(C.eglCreatePbufferSurface, of(display), of(config), GlHost.put(attrib_list, 0), 0);
        GlHost.done();
        return surface(surface);
    }

    @Override
    public EGLSurface eglCreatePixmapSurface(EGLDisplay display, EGLConfig config, Object native_pixmap, int[] attrib_list) {
        return NO_SURFACE;
    }

    @Override
    public EGLSurface eglCreateWindowSurface(EGLDisplay display, EGLConfig config, Object native_window, int[] attrib_list) {
        return surface(EglHost.createWindowSurface(of(display), of(config), native_window, attrib_list, 0));
    }

    @Override
    public boolean eglDestroyContext(EGLDisplay display, EGLContext context) {
        return EglHost.ok(GlHost.call(C.eglDestroyContext, of(display), of(context), 0, 0));
    }

    @Override
    public boolean eglDestroySurface(EGLDisplay display, EGLSurface surface) {
        return EglHost.destroySurface(of(display), of(surface));
    }

    @Override
    public boolean eglGetConfigAttrib(EGLDisplay display, EGLConfig config, int attribute, int[] value) {
        return EglHost.query(C.eglGetConfigAttrib, of(display), of(config), attribute, value, 0);
    }

    @Override
    public EGLContext eglGetCurrentContext() {
        final long context = GlHost.call(C.eglGetCurrentContext, 0, 0, 0, 0);
        return context == 0 ? NO_CONTEXT : new Context(context);
    }

    @Override
    public EGLDisplay eglGetCurrentDisplay() {
        final long display = GlHost.call(C.eglGetCurrentDisplay, 0, 0, 0, 0);
        return display == 0 ? NO_DISPLAY : new Display(display);
    }

    @Override
    public EGLSurface eglGetCurrentSurface(int readdraw) {
        return surface(GlHost.call(C.eglGetCurrentSurface, readdraw, 0, 0, 0));
    }

    @Override
    public EGLDisplay eglGetDisplay(Object native_display) {
        final long display = GlHost.call(C.eglGetDisplay, 0, 0, 0, 0);
        return display == 0 ? NO_DISPLAY : new Display(display);
    }

    @Override
    public int eglGetError() {
        return (int) GlHost.call(C.eglGetError, 0, 0, 0, 0);
    }

    @Override
    public boolean eglInitialize(EGLDisplay display, int[] major_minor) {
        final long major = GlHost.put(new int[2], 0);
        final boolean ok = EglHost.ok(GlHost.call(C.eglInitialize, of(display), major, major + 4, 0));
        if (major_minor != null && major_minor.length >= 2) {
            final int[] version = new int[2];
            GlHost.get(major, version, 0);
            major_minor[0] = version[0];
            major_minor[1] = version[1];
        }
        GlHost.done();
        return ok;
    }

    @Override
    public boolean eglMakeCurrent(EGLDisplay display, EGLSurface draw, EGLSurface read, EGLContext context) {
        return EglHost.ok(GlHost.call(C.eglMakeCurrent, of(display), of(draw), of(read), of(context)));
    }

    @Override
    public boolean eglQueryContext(EGLDisplay display, EGLContext context, int attribute, int[] value) {
        return EglHost.query(C.eglQueryContext, of(display), of(context), attribute, value, 0);
    }

    @Override
    public String eglQueryString(EGLDisplay display, int name) {
        return GlHost.string(GlHost.call(C.eglQueryString, of(display), name, 0, 0));
    }

    @Override
    public boolean eglQuerySurface(EGLDisplay display, EGLSurface surface, int attribute, int[] value) {
        return EglHost.query(C.eglQuerySurface, of(display), of(surface), attribute, value, 0);
    }

    @Override
    public boolean eglSwapBuffers(EGLDisplay display, EGLSurface surface) {
        return EglHost.ok(GlHost.call(C.eglSwapBuffers, of(display), of(surface), 0, 0));
    }

    /** The display stays: others in the process may use it. */
    @Override
    public boolean eglTerminate(EGLDisplay display) {
        return true;
    }

    @Override
    public boolean eglWaitGL() {
        return EglHost.ok(GlHost.call(C.eglWaitGL, 0, 0, 0, 0));
    }

    @Override
    public boolean eglWaitNative(int engine, Object bindTarget) {
        return EglHost.ok(GlHost.call(C.eglWaitNative, engine, 0, 0, 0));
    }

    private static final class C {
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
        static final int eglQueryContext = GlHost.find("eglQueryContext");
        static final int eglQueryString = GlHost.find("eglQueryString");
        static final int eglQuerySurface = GlHost.find("eglQuerySurface");
        static final int eglSwapBuffers = GlHost.find("eglSwapBuffers");
        static final int eglWaitGL = GlHost.find("eglWaitGL");
        static final int eglWaitNative = GlHost.find("eglWaitNative");
    }
}
