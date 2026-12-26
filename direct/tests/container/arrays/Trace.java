package axrb.test.arrays;

import java.util.IdentityHashMap;

/** What the random methods (programs.py) call: everything that shows which array a method uses, when, and what is in it. */
public final class Trace {
    /** 0, which no compiler knows: R8 makes one object for every Integer.valueOf(1000) in a method. */
    static final int zero = Integer.getInteger("axrb.zero", 0);

    private static StringBuilder text = new StringBuilder();
    private static IdentityHashMap<Object, Integer> objects = new IdentityHashMap<>();

    static String take() {
        final String done = text.toString();
        text = new StringBuilder();
        objects = new IdentityHashMap<>();
        return done;
    }

    static void add(Object value) {
        text.append(value).append(' ');
    }

    /** The how-manieth object this is: a second array with the same content has another number. */
    static int id(Object array) {
        if (array == null) return -1;
        final Integer known = objects.putIfAbsent(array, objects.size());
        final int id = known != null ? known : objects.size() - 1;
        add("#" + id);
        return id;
    }

    static <T> T same(T array) {
        id(array);
        return array;
    }

    /** Changes the array and returns what it was. */
    static int bump(int[] a) {
        id(a);
        final int old = a[0];
        a[0] = old * 3 + 1;
        return old;
    }

    static int bump(long[] a) {
        id(a);
        final long old = a[a.length - 1];
        a[a.length - 1] = old * 3 + 1;
        return (int) (old ^ old >>> 32);
    }

    static int bump(float[] a) {
        id(a);
        return (int) (a[0] = a[0] * 0.5f + 1);
    }

    static int bump(double[] a) {
        id(a);
        return (int) (a[0] = a[0] * 0.5 + 1);
    }

    static int bump(byte[] a) {
        id(a);
        return a[0]++;
    }

    static int bump(char[] a) {
        id(a);
        return a[0]++;
    }

    static int bump(short[] a) {
        id(a);
        return a[0]--;
    }

    static int bump(boolean[] a) {
        id(a);
        return (a[0] = !a[0]) ? 1 : 0;
    }

    static int bump(Object[] a) {
        id(a);
        final Object first = a[0];
        for (int i = 1; i < a.length; ++i) a[i - 1] = a[i];
        a[a.length - 1] = first;
        return first == null ? 0 : first instanceof String s ? s.length() : 7;
    }

    static int bump(int[][] a) {
        return bump(a[a.length - 1]);
    }

    /** What is in an array, without its identity, and without the sign of a zero: dex2jar makes 0.0 of a constant -0.0. */
    static String show(Object value) {
        if (value instanceof Float f) value = f + 0f;
        if (value instanceof Double d) value = d + 0.;
        if (value == null || !value.getClass().isArray()) return String.valueOf(value);
        final StringBuilder out = new StringBuilder(value.getClass().getName()).append('{');
        for (int i = 0; i < java.lang.reflect.Array.getLength(value); ++i) out.append(show(java.lang.reflect.Array.get(value, i))).append(',');
        return out.append('}').toString();
    }

    static String all(Object... values) {
        id(values);
        return show(values);
    }

    private Trace() {}
}
