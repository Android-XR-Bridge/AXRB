import java.lang.annotation.Retention;
import java.lang.annotation.RetentionPolicy;
import java.util.StringJoiner;

/** Constants wherever DEX code has some, printed with all their bits: 0.0 and -0.0 are ==, but not the same. */
@Main.Values(f = -0f, d = -0., fs = {0f, -0f}, ds = {-0., 0.})
public final class Main {
    @Retention(RetentionPolicy.RUNTIME)
    @interface Values {
        float f();
        double d();
        float[] fs();
        double[] ds();
        float defaultF() default -0f;
        double defaultD() default -0.;
    }

    static final float F = -0f, POSITIVE_F = 0f;
    static final double D = -0., POSITIVE_D = 0.;
    static float changingF = -0f;
    static double changingD = -0.;
    final float ownF = -0f;
    double ownD = -0.;

    static String bits(float... values) {
        StringJoiner all = new StringJoiner(" ");
        for (float f : values) all.add(Integer.toHexString(Float.floatToRawIntBits(f)));
        return all.toString();
    }

    static String bits(double... values) {
        StringJoiner all = new StringJoiner(" ");
        for (double d : values) all.add(Long.toHexString(Double.doubleToRawLongBits(d)));
        return all.toString();
    }

    static void print(String name, String value) {
        System.out.println("= " + name + ": " + value);
    }

    static float chosenF(int n) {
        return n > 0 ? -0f : 0f;
    }

    static double chosenD(int n) {
        return n > 0 ? -0. : 0.;
    }

    /** -0f and Integer.MIN_VALUE have the same bits, and so has the first half of -0.0. */
    static String sameBits(int n) {
        return bits(n > 5 ? 1f : -0f) + (n ^ Integer.MIN_VALUE) + bits(n > 5 ? 1. : -0.) + (n ^ Long.MIN_VALUE);
    }

    public static void main(String[] args) throws Exception {
        int n = args.length + 1;
        print("float", bits(-0f, 0f, 1f, -1f, 2f, 3f, Float.MIN_VALUE, -Float.MIN_VALUE, Float.NaN, Float.NEGATIVE_INFINITY));
        print("double", bits(-0., 0., 1., -1., 2., 3., Double.MIN_VALUE, -Double.MIN_VALUE, Double.NaN, Double.NEGATIVE_INFINITY));
        print("int", (n + 0) + " " + (n | -1) + " " + (n + 5) + " " + (n + 6) + " " + (n + 127) + " " + (n + 128) + " " + (n - 128) + " " + (n - 129) + " "
                + (n + 32767) + " " + (n + 32768) + " " + (n - 32768) + " " + (n - 32769) + " " + (n ^ Integer.MIN_VALUE));
        print("long", n * 0L + " " + (n | -1L) + " " + (n + 1L) + " " + (n + 2L) + " " + (n - (1L << 40)) + " " + (n ^ Long.MIN_VALUE));
        print("chosen", bits(chosenF(n), chosenF(-n)) + " " + bits(chosenD(n), chosenD(-n)));
        print("same bits", sameBits(n));
        print("calls", bits(Math.copySign(n, -0f), Math.max(-0f, n - 1), Math.min(-0f, n - 1)) + " " + bits(Math.atan2(-0., -n), Math.sqrt(-0.), n / -0.));
        print("sums", bits(-0f + chosenF(n), 0f + chosenF(n)) + " " + bits(-0. * n, -0. + chosenD(n)));
        print("final fields", bits(F, POSITIVE_F) + " " + bits(D, POSITIVE_D));
        print("their values", bits(Main.class.getDeclaredField("F").getFloat(null)) + " " + bits(Main.class.getDeclaredField("D").getDouble(null)));
        print("fields", bits(changingF) + " " + bits(changingD) + " " + bits(new Main().ownF) + " " + bits(new Main().ownD));
        Values values = Main.class.getAnnotation(Values.class);
        print("annotation", bits(values.f(), values.defaultF()) + " " + bits(values.fs()) + " " + bits(values.d(), values.defaultD()) + " " + bits(values.ds()));
        print("text", -0f + " " + chosenD(n) + " " + Float.valueOf(-0f).equals(0f) + " " + Double.compare(-0., 0.));
        Object[] types = {int.class, long.class, float.class, double.class, boolean.class, byte.class, char.class, short.class, int[].class, String.class};
        print("types", java.util.Arrays.toString(types));
        changingF = changingF * n + 0f;
        changingD = n;
        print("written", bits(changingF) + " " + bits(changingD));
    }
}
