package com.axrb.runtime;

import java.lang.reflect.Constructor;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.ArrayList;
import java.util.List;

/** Reflection helpers for the host's JNI bridge (signatures of methods). */
public final class Reflection {
    private Reflection() {}

    /** The JNI descriptor of a Method or Constructor object. */
    public static String descriptor(Object member) {
        Class<?>[] params;
        Class<?> result;
        if (member instanceof Method m) {
            params = m.getParameterTypes();
            result = m.getReturnType();
        } else if (member instanceof Constructor<?> c) {
            params = c.getParameterTypes();
            result = void.class;
        } else {
            return "()V";
        }
        StringBuilder b = new StringBuilder("(");
        for (Class<?> p : params) b.append(type(p));
        return b.append(')').append(type(result)).toString();
    }

    /** Descriptors of the native methods named `name` declared by `cls`. */
    public static String[] nativeDescriptors(Class<?> cls, String name) {
        List<String> found = new ArrayList<>();
        for (Method m : cls.getDeclaredMethods())
            if (Modifier.isNative(m.getModifiers()) && m.getName().equals(name)) found.add(descriptor(m));
        return found.toArray(new String[0]);
    }

    /** "name descriptor" of every native method declared by the named class (not initialised). */
    public static String[] nativeMethods(String className) {
        List<String> found = new ArrayList<>();
        try {
            Class<?> cls = Class.forName(className, false, Reflection.class.getClassLoader());
            for (Method m : cls.getDeclaredMethods())
                if (Modifier.isNative(m.getModifiers())) found.add(m.getName() + " " + descriptor(m));
        } catch (ClassNotFoundException e) {
            // reported by the caller as an empty list
        }
        return found.toArray(new String[0]);
    }

    static String type(Class<?> c) {
        if (c.isArray()) return c.getName().replace('.', '/');
        if (c == void.class) return "V";
        if (c == boolean.class) return "Z";
        if (c == byte.class) return "B";
        if (c == char.class) return "C";
        if (c == short.class) return "S";
        if (c == int.class) return "I";
        if (c == long.class) return "J";
        if (c == float.class) return "F";
        if (c == double.class) return "D";
        return "L" + c.getName().replace('.', '/') + ";";
    }
}
