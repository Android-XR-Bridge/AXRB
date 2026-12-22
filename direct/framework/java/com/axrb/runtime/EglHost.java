package com.axrb.runtime;

import android.graphics.SurfaceTexture;
import android.view.Surface;
import android.view.SurfaceHolder;
import java.util.concurrent.ConcurrentHashMap;

/** The host's EGL with its handles as numbers, for EGL14 and EGL10. */
public final class EglHost {
    private EglHost() {}

    private static final int CREATE_WINDOW_SURFACE = GlHost.find("eglCreateWindowSurface");
    private static final int DESTROY_SURFACE = GlHost.find("eglDestroySurface");

    /** The ANativeWindow of each window surface. */
    private static final ConcurrentHashMap<Long, Long> sWindows = new ConcurrentHashMap<Long, Long>();

    public static boolean ok(long result) {
        return (result & 1) != 0;
    }

    /** `out` gets the results; the command takes the list last. */
    public static boolean query(int command, long display, long object, int attribute, int[] out, int offset) {
        final long at = GlHost.put(out, offset);
        final boolean ok = ok(GlHost.call(command, display, object, attribute, at));
        GlHost.get(at, out, offset);
        GlHost.done();
        return ok;
    }

    public static long createWindowSurface(long display, long config, Object window, int[] attributes, int offset) {
        final Surface surface;
        if (window instanceof SurfaceHolder) {
            surface = ((SurfaceHolder) window).getSurface();
        } else if (window instanceof SurfaceTexture) {
            surface = new Surface((SurfaceTexture) window);
        } else if (window instanceof Surface) {
            surface = (Surface) window;
        } else {
            throw new UnsupportedOperationException(
                    "eglCreateWindowSurface() can only be called with an instance of Surface, SurfaceTexture or SurfaceHolder");
        }
        if (surface == null || !surface.isValid()) throw new IllegalArgumentException("Make sure the surface is valid");
        final long opened = GlHost.openWindow(surface);
        final long made = GlHost.call(CREATE_WINDOW_SURFACE, display, config, opened, GlHost.put(attributes, offset));
        GlHost.done();
        if (made != 0) {
            sWindows.put(made, opened);
        } else {
            GlHost.closeWindow(opened);
        }
        return made;
    }

    public static boolean destroySurface(long display, long surface) {
        final boolean ok = ok(GlHost.call(DESTROY_SURFACE, display, surface, 0, 0));
        final Long window = sWindows.remove(surface);
        if (window != null) GlHost.closeWindow(window);
        return ok;
    }

    /** Fills `handles`; false if the command failed. */
    public static boolean chooseConfig(int command, long display, int[] attributes, int offset, long[] handles, int size,
            int[] count, int countOffset) {
        final long list = GlHost.put(attributes, offset), out = GlHost.put(handles, 0), n = GlHost.put(new int[1], 0);
        final boolean ok = ok(GlHost.call(command, display, list, out, handles == null ? 0 : size, n, 0, 0, 0, 0, 0, 0, 0, 0,
                0, 0));
        if (handles != null) GlHost.get(out, handles, 0);
        final int[] found = new int[1];
        GlHost.get(n, found, 0);
        GlHost.done();
        if (ok && count != null) count[countOffset] = found[0];
        return ok;
    }
}
