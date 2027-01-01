package axrb.test.arrays;

import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.Set;

/**
 * Arrays and boxed numbers that are made once and used at one place in the code, but several
 * times. dex2jar by itself moves them to that place, and each method but the last four returns
 * something else.
 */
final class Cases {
    static int ints(int n) {
        int last = 0;
        int[] a = {5, 6, 7};
        for (int i = 0; i < n; ++i) last = Trace.bump(a);
        return last;
    }

    static int longs(int n) {
        int last = 0;
        long[] a = {1L, 1L << 40, 3L, 4L, 5L};
        for (int i = 0; i < n; ++i) last = Trace.bump(a);
        return last;
    }

    static int doubles(int n) {
        int last = 0;
        double[] a = {15, 2.5, 3.5};
        for (int i = 0; i < n; ++i) last = Trace.bump(a);
        return last;
    }

    static int bytes(int n) {
        int last = 0, i = 0;
        byte[] a = {1, 2, 3, 4, 5, 6, 7, 8, 9};
        while (i++ < n) last = Trace.bump(a);
        return last;
    }

    static int chars(int n) {
        int last;
        char[] a = {'a', 'b'};
        do {
            last = Trace.bump(a);
        } while (--n > 0);
        return last;
    }

    static int strings(int n) {
        int last = 0;
        String[] a = {"x", "yy", "zzz"};
        for (int i = 0; i < n; ++i) last = Trace.bump(a);
        return last;
    }

    static int noElements(int n) {
        Set<Object> seen = Collections.newSetFromMap(new IdentityHashMap<>());
        Object[] a = {};
        for (int i = 0; i < n; ++i) seen.add(a);
        return seen.size();
    }

    static int inAnotherArray(int n) {
        int last = 0;
        int[] inner = {5};
        for (int i = 0; i < n; ++i) last = Trace.bump(new int[][] {null, inner});
        return last;
    }

    static int boxedInt(int n) {
        Set<Object> seen = Collections.newSetFromMap(new IdentityHashMap<>());
        Integer a = n + 1000;
        for (int i = 0; i < n; ++i) seen.add(a);
        return seen.size();
    }

    static int boxedDouble(int n) {
        Set<Object> seen = Collections.newSetFromMap(new IdentityHashMap<>());
        Double a = n / 7.;
        while (--n >= 0) {
            if (n != 1) seen.add(a);
        }
        return seen.size();
    }

    static int text(int n) {
        Set<Object> seen = Collections.newSetFromMap(new IdentityHashMap<>());
        String a = String.valueOf(n + 1000L);
        for (int i = 0; i < n; ++i) seen.add(a);
        return seen.size();
    }

    static int variables(int n, int v) {
        int sum = 0;
        int[] a = {v, v + 1};
        for (int i = 0; i < n; ++i) {
            v += 10;
            sum += Trace.bump(a) + v;
        }
        return sum;
    }

    static int inHandler(int n) {
        int last = 0;
        int[] a = {7};
        for (int i = 0; i < n; ++i) {
            try {
                Integer.parseInt("x" + i);
            } catch (NumberFormatException e) {
                last = Trace.bump(a);
            }
        }
        return last;
    }

    static int innerLoop(int n) {
        int sum = 0;
        for (int i = 0; i < n; ++i) {
            int[] a = {i};
            for (int j = 0; j < n; ++j) sum += Trace.bump(a);
        }
        return sum;
    }

    /** A new array for each round. */
    static int madeInLoop(int n) {
        int sum = 0;
        for (int i = 0; i < n; ++i) sum += Trace.bump(new int[] {i, 6, 7});
        return sum;
    }

    static int boxedInLoop(int n) {
        Set<Object> seen = Collections.newSetFromMap(new IdentityHashMap<>());
        for (int i = 0; i < n; ++i) seen.add(i + 1000);
        return seen.size();
    }

    static int twoDimensions(int n) {
        int last = 0;
        int[][] a = new int[2][3];
        for (int i = 0; i < n; ++i) last = Trace.bump(a);
        return last;
    }

    static int inBranch(int n, int v) {
        int[] a = {v, 2};
        v = 100;
        return n > 1 ? Trace.bump(a) + v : v;
    }

    static void all(int n) {
        final int[] results = {ints(n), longs(n), doubles(n), bytes(n), chars(n), strings(n), noElements(n), inAnotherArray(n), boxedInt(n), boxedDouble(n),
                               text(n), variables(n, n), inHandler(n), innerLoop(n), madeInLoop(n), boxedInLoop(n), twoDimensions(n), inBranch(n, n)};
        for (int i = 0; i < results.length; ++i) System.out.println("Cases." + i + ": " + results[i]);
        Trace.take();
    }

    private Cases() {}
}
