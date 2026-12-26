/** Handlers around a single instruction that throws. */
public class Main {
    private interface Test {
        Object run();
    }

    private static void say(String what, Test test) {
        String text;
        try {
            text = String.valueOf(test.run());
        } catch (Throwable e) {  // the other tests still run
            text = "not caught: " + e.getClass().getName();
        }
        System.out.println("= " + what + ": " + text);
    }

    /** What nothing can be concluded about at build time. */
    private static int number(String text) {
        return Integer.parseInt(text);
    }

    // ---- Arrays

    private static int load(int[] a, int i) {
        try {
            return a[i];
        } catch (ArrayIndexOutOfBoundsException e) {
            return -1;
        } catch (NullPointerException e) {
            return -2;
        }
    }

    private static String loadUnused(int[] a, int i) {
        try {
            final int unused = a[i];
            return "read";
        } catch (IndexOutOfBoundsException e) {
            return "caught";
        }
    }

    private static String store(int[] a, int i) {
        try {
            a[i] = 7;
            return "stored";
        } catch (ArrayIndexOutOfBoundsException | NullPointerException e) {
            return "caught " + e.getClass().getSimpleName();
        }
    }

    private static String others(int i) {
        final StringBuilder text = new StringBuilder();
        final byte[] bytes = new byte[2];
        final boolean[] booleans = new boolean[2];
        final char[] chars = new char[2];
        final short[] shorts = new short[2];
        final long[] longs = new long[2];
        final float[] floats = new float[2];
        final double[] doubles = new double[2];
        final Object[] objects = new String[] {"a", "b"};
        try {
            bytes[i] = 1;
        } catch (ArrayIndexOutOfBoundsException e) {
            text.append("byte ");
        }
        try {
            booleans[i] = !booleans[i];
        } catch (ArrayIndexOutOfBoundsException e) {
            text.append("boolean ");
        }
        try {
            chars[0] = chars[i];
        } catch (ArrayIndexOutOfBoundsException e) {
            text.append("char ");
        }
        try {
            shorts[i]++;
        } catch (ArrayIndexOutOfBoundsException e) {
            text.append("short ");
        }
        try {
            text.append(longs[i]);
        } catch (ArrayIndexOutOfBoundsException e) {
            text.append("long ");
        }
        try {
            floats[i] = 1.5f;
        } catch (ArrayIndexOutOfBoundsException e) {
            text.append("float ");
        }
        try {
            doubles[0] += doubles[i];
        } catch (ArrayIndexOutOfBoundsException e) {
            text.append("double ");
        }
        try {
            objects[0] = objects[i];
        } catch (ArrayIndexOutOfBoundsException e) {
            text.append("Object ");
        }
        try {
            objects[1] = i;
        } catch (ArrayStoreException e) {
            text.append("store");
        }
        return text.toString();
    }

    private static int length(int[] a) {
        try {
            return a.length;
        } catch (NullPointerException e) {
            return -1;
        }
    }

    private static int create(int size) {
        try {
            return new int[size].length;
        } catch (NegativeArraySizeException e) {
            return -1;
        }
    }

    // ---- Division

    private static int remainder(int a, int b) {
        try {
            return a % b;
        } catch (ArithmeticException e) {
            return -1;
        }
    }

    private static long remainder(long a, long b) {
        try {
            return a % b;
        } catch (ArithmeticException e) {
            return -1;
        }
    }

    private static String remainderUnused(int a, int b) {
        try {
            final int unused = a % b;
            return "divided";
        } catch (ArithmeticException e) {
            return "caught";
        }
    }

    private static long quotient(int a, long b) {
        try {
            return a / (int) b + a / b;
        } catch (ArithmeticException e) {
            return -1;
        }
    }

    // ---- More around it

    private static String cleaned(int[] a, int i) {
        String text = "";
        try {
            try {
                text += a[i] % i;
            } finally {
                text += " finally";
            }
        } catch (ArrayIndexOutOfBoundsException e) {
            text += " array";
        } catch (ArithmeticException e) {
            text += " division";
        }
        return text;
    }

    private static String locked(Object lock, int[] a, int i) {
        String text;
        try {
            synchronized (lock) {
                a[i] = a[i + 1] % i;
                text = "done";
            }
        } catch (ArrayIndexOutOfBoundsException e) {
            text = "array";
        } catch (ArithmeticException e) {
            text = "division";
        }
        return text + (Thread.holdsLock(lock) ? ", still locked" : "");
    }

    /** The first index that is too large ends the loop. */
    private static int sum(int[] a) {
        int sum = 0;
        try {
            for (int i = 0;; ++i) sum += a[i];
        } catch (ArrayIndexOutOfBoundsException e) {
            return sum;
        }
    }

    public static void main(String[] arguments) {
        final int[] a = {5, 6, 7, 8}, none = number("4") == 4 ? null : a;
        for (int i : new int[] {number("2"), number("4"), number("-1")}) {
            say("load " + i, () -> load(a, i));
            say("load, not used " + i, () -> loadUnused(a, i));
            say("store " + i, () -> store(a.clone(), i));
            say("other types " + (i - 1), () -> others(i - 1));
            say("new " + i, () -> create(i));
            say("finally " + i, () -> cleaned(a, i));
            say("lock " + i, () -> locked(new Object(), a.clone(), i));
        }
        say("load, null", () -> load(none, 0));
        say("store, null", () -> store(none, 0));
        say("length", () -> length(a) + length(none));
        say("sum", () -> sum(a));
        for (int b : new int[] {number("3"), number("0")}) {
            say("% " + b, () -> remainder(17, b));
            say("%, long " + b, () -> remainder(17L, (long) b));
            say("%, not used " + b, () -> remainderUnused(17, b));
            say("/ " + b, () -> quotient(17, b));
            say("finally, % " + b, () -> cleaned(a, b));
            say("lock, % " + b, () -> locked(Main.class, a.clone(), b));
        }
    }
}
