package com.axrb.runtime;

import android.util.Log;
import java.lang.reflect.Constructor;
import java.lang.reflect.Modifier;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Behind the parts of Android's public API this framework only has the
 * signatures of (tools/ApiStubs.java adds them at build time): they do nothing
 * and return an empty value, and the log says once which ones an app used.
 */
public final class ApiStub {
    private static final ConcurrentHashMap<String, Boolean> USED = new ConcurrentHashMap<>();

    private ApiStub() {}

    public static void used(String what) {
        if (USED.putIfAbsent(what, Boolean.TRUE) == null) Log.w("AXRB", "not implemented, did nothing: " + what);
    }

    /** An instance of a generated class, null if `name` is none. */
    public static Object create(String name) {
        try {
            final Class<?> c = Class.forName(name);
            if (Modifier.isAbstract(c.getModifiers())) return null;
            final Constructor<?> make = c.getConstructor(ApiStub.class);
            return make.newInstance((Object) null);
        } catch (ReflectiveOperationException e) {
            return null;
        }
    }
}
