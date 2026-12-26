import java.util.function.DoublePredicate;
import java.util.function.IntPredicate;
import java.util.function.IntUnaryOperator;
import java.util.function.LongPredicate;
import java.util.function.Predicate;

/**
 * Comparisons with a constant on either side. The constant is in a variable of its
 * own, because D8 then leaves it on its side of the comparison in a debug build.
 */
public class Main {
    static final int[] INTS = {Integer.MIN_VALUE, -5, -1, 0, 1, 5, 'a', Integer.MAX_VALUE};
    static final long[] LONGS = {Long.MIN_VALUE, -1L << 32, -1, 0, 1, 1L << 32, Long.MAX_VALUE};
    static final double[] DOUBLES = {Double.NEGATIVE_INFINITY, -1, -0.0, 0, Double.MIN_VALUE, 1, Double.POSITIVE_INFINITY, Double.NaN};

    static void ints(String name, IntPredicate... tests) {
        for (IntPredicate test : tests) {
            StringBuilder s = new StringBuilder("= ").append(name);
            for (int n : INTS) s.append(test.test(n) ? " 1" : " 0");
            System.out.println(s);
        }
    }

    static void longs(String name, LongPredicate... tests) {
        for (LongPredicate test : tests) {
            StringBuilder s = new StringBuilder("= ").append(name);
            for (long n : LONGS) s.append(test.test(n) ? " 1" : " 0");
            System.out.println(s);
        }
    }

    static void doubles(String name, DoublePredicate... tests) {
        for (DoublePredicate test : tests) {
            StringBuilder s = new StringBuilder("= ").append(name);
            for (double n : DOUBLES) s.append(test.test(n) ? " 1" : " 0");
            System.out.println(s);
        }
    }

    static void objects(String name, Predicate<Object> test) {
        System.out.println("= " + name + " " + test.test(null) + " " + test.test(name));
    }

    static void numbers(String name, IntUnaryOperator... tests) {
        for (IntUnaryOperator test : tests) {
            StringBuilder s = new StringBuilder("= ").append(name);
            for (int n = -3; n <= 5; ++n) {
                String result;
                try {
                    result = "" + test.applyAsInt(n);
                } catch (ArithmeticException e) {
                    result = "/0";
                }
                s.append(' ').append(result);
            }
            System.out.println(s);
        }
    }

    // int, the constant first and the constant last; as a condition, as a value and negated.
    static boolean zeroLt(int n) { int zero = 0; if (zero < n) return true; return false; }
    static boolean zeroLe(int n) { int zero = 0; if (zero <= n) return true; return false; }
    static boolean zeroGt(int n) { int zero = 0; if (zero > n) return true; return false; }
    static boolean zeroGe(int n) { int zero = 0; if (zero >= n) return true; return false; }
    static boolean zeroEq(int n) { int zero = 0; if (zero == n) return true; return false; }
    static boolean zeroNe(int n) { int zero = 0; if (zero != n) return true; return false; }
    static boolean ltZero(int n) { int zero = 0; if (n < zero) return true; return false; }
    static boolean leZero(int n) { int zero = 0; if (n <= zero) return true; return false; }
    static boolean gtZero(int n) { int zero = 0; if (n > zero) return true; return false; }
    static boolean geZero(int n) { int zero = 0; if (n >= zero) return true; return false; }
    static boolean eqZero(int n) { int zero = 0; if (n == zero) return true; return false; }
    static boolean neZero(int n) { int zero = 0; if (n != zero) return true; return false; }
    static boolean valueLt(int n) { int zero = 0; return zero < n; }
    static boolean valueLe(int n) { int zero = 0; return zero <= n; }
    static boolean valueGt(int n) { int zero = 0; return zero > n; }
    static boolean valueGe(int n) { int zero = 0; return zero >= n; }
    static boolean notLt(int n) { int zero = 0; if (!(zero < n)) return true; return false; }
    static boolean notLe(int n) { int zero = 0; if (!(zero <= n)) return true; return false; }
    static boolean notGt(int n) { int zero = 0; if (!(zero > n)) return true; return false; }
    static boolean notGe(int n) { int zero = 0; if (!(zero >= n)) return true; return false; }
    static boolean literalLt(int n) { return 0 < n; }
    static boolean literalGe(int n) { return 0 >= n; }
    static boolean fiveLt(int n) { int five = 5; if (five < n) return true; return false; }
    static boolean fiveGe(int n) { int five = 5; if (five >= n) return true; return false; }
    static boolean ltFive(int n) { int five = 5; if (n < five) return true; return false; }
    static boolean geFive(int n) { int five = 5; if (n >= five) return true; return false; }
    static boolean bothLt(int n) { int zero = 0, other = 0; if (zero < other) return n > 0; return n < 0; }
    static boolean bothLe(int n) { int zero = 0, other = 0; if (zero <= other) return n > 0; return n < 0; }

    // The smaller types, with 0 and with another constant.
    static boolean charLt(char c) { char zero = 0; if (zero < c) return true; return false; }
    static boolean charGe(char c) { char zero = 0; if (zero >= c) return true; return false; }
    static boolean charGtZero(char c) { char zero = 0; if (c > zero) return true; return false; }
    static boolean aLe(char c) { char a = 'a'; if (a <= c) return true; return false; }
    static boolean gtA(char c) { char a = 'a'; if (c > a) return true; return false; }
    static boolean byteLt(byte b) { byte zero = 0; if (zero < b) return true; return false; }
    static boolean byteGe(byte b) { byte zero = 0; if (zero >= b) return true; return false; }
    static boolean byteLeZero(byte b) { byte zero = 0; if (b <= zero) return true; return false; }
    static boolean minusFiveGt(byte b) { byte five = -5; if (five > b) return true; return false; }
    static boolean shortLe(short s) { short zero = 0; if (zero <= s) return true; return false; }
    static boolean shortGt(short s) { short zero = 0; if (zero > s) return true; return false; }
    static boolean falseEq(boolean b) { boolean no = false; if (no == b) return true; return false; }
    static boolean falseNe(boolean b) { boolean no = false; if (no != b) return true; return false; }
    static boolean eqFalse(boolean b) { boolean no = false; if (b == no) return true; return false; }
    static boolean trueEq(boolean b) { boolean yes = true; if (yes == b) return true; return false; }
    static boolean nullEq(Object o) { Object none = null; if (none == o) return true; return false; }
    static boolean nullNe(Object o) { Object none = null; if (none != o) return true; return false; }
    static boolean eqNull(Object o) { Object none = null; if (o == none) return true; return false; }
    static boolean neNull(Object o) { Object none = null; if (o != none) return true; return false; }

    // Through cmp-long, cmpl and cmpg, whose result is then compared with 0.
    static boolean longLt(long n) { long zero = 0; if (zero < n) return true; return false; }
    static boolean longLe(long n) { long zero = 0; if (zero <= n) return true; return false; }
    static boolean longGt(long n) { long zero = 0; if (zero > n) return true; return false; }
    static boolean longGe(long n) { long zero = 0; if (zero >= n) return true; return false; }
    static boolean longEq(long n) { long zero = 0; if (zero == n) return true; return false; }
    static boolean longNe(long n) { long zero = 0; if (zero != n) return true; return false; }
    static boolean ltLong(long n) { long zero = 0; if (n < zero) return true; return false; }
    static boolean geLong(long n) { long zero = 0; if (n >= zero) return true; return false; }
    static boolean floatLt(float f) { float zero = 0; if (zero < f) return true; return false; }
    static boolean floatLe(float f) { float zero = 0; if (zero <= f) return true; return false; }
    static boolean floatGt(float f) { float zero = 0; if (zero > f) return true; return false; }
    static boolean floatGe(float f) { float zero = 0; if (zero >= f) return true; return false; }
    static boolean floatEq(float f) { float zero = 0; if (zero == f) return true; return false; }
    static boolean floatNe(float f) { float zero = 0; if (zero != f) return true; return false; }
    static boolean floatNotLt(float f) { float zero = 0; if (!(zero < f)) return true; return false; }
    static boolean floatNotGe(float f) { float zero = 0; if (!(zero >= f)) return true; return false; }
    static boolean ltFloat(float f) { float zero = 0; if (f < zero) return true; return false; }
    static boolean geFloat(float f) { float zero = 0; if (f >= zero) return true; return false; }
    static boolean doubleLt(double d) { double zero = 0; if (zero < d) return true; return false; }
    static boolean doubleLe(double d) { double zero = 0; if (zero <= d) return true; return false; }
    static boolean doubleGt(double d) { double zero = 0; if (zero > d) return true; return false; }
    static boolean doubleGe(double d) { double zero = 0; if (zero >= d) return true; return false; }
    static boolean doubleEq(double d) { double zero = 0; if (zero == d) return true; return false; }
    static boolean doubleNe(double d) { double zero = 0; if (zero != d) return true; return false; }
    static boolean doubleNotLe(double d) { double zero = 0; if (!(zero <= d)) return true; return false; }
    static boolean doubleNotGt(double d) { double zero = 0; if (!(zero > d)) return true; return false; }
    static boolean leDouble(double d) { double zero = 0; if (d <= zero) return true; return false; }
    static boolean gtDouble(double d) { double zero = 0; if (d > zero) return true; return false; }
    // 0 against the result of such a comparison that is an int of the program.
    static boolean compareLt(double d) { int zero = 0; if (zero < Double.compare(d, 1)) return true; return false; }
    static boolean compareGe(long n) { int zero = 0; if (zero >= Long.compare(n, 1)) return true; return false; }

    // Loops, also ones that return in their first round: their variable is always 0.
    static int once(int n) { for (int i = 0; i < n; ++i) { if (n != 77) return 100 + i; } return -1; }
    static int onceUp(int n) { for (int i = 0; i <= n; ++i) return 100 + i; return -1; }
    static int onceDown(int n) { for (int i = 0; i > n; --i) return 100 + i; return -1; }
    static int onceDownTo(int n) { for (int i = 0; i >= n; --i) return 100 + i; return -1; }
    static int onceWhile(int n) { int i = 0; while (i < n) { i += 7; break; } return i; }
    static int first(int n) { int[] numbers = new int[Math.max(n, 0)]; for (int i = 0; i < numbers.length; ++i) return numbers[i] + 100; return -1; }
    static int around(int n) { int i = 0, sum = 0; if (i < n) do sum += i + 1; while (++i < n); return sum; }
    static int count(int n) { int sum = 0; for (int i = 0; i < n; ++i) sum += i + 1; return sum; }
    static int countDown(int n) { int sum = 0; for (int i = 0; i > n; --i) sum += i - 1; return sum; }
    static int most(int n) { int best = 0; return best > n ? best : n; }
    static int least(int n) { int best = 0; return best < n ? best : n; }
    static int between(int n) { int low = 0, high = 3; if (low <= n && n < high) return n; return low > n ? low : high; }
    // Never comes to a second round, so dex2jar puts the 0 into the comparison itself, in release builds too.
    static int divided(int n) { int last = 1; for (int i = 0; i < 3; ++i) last = n / 0; return last; }
    static int dividedDown(int n) { int last = 1; for (int i = 0; i > -3; --i) last = n / 0; return last; }

    public static void main(String[] args) {
        ints("0 < n", Main::zeroLt, Main::valueLt, Main::notLt, Main::literalLt);
        ints("0 <= n", Main::zeroLe, Main::valueLe, Main::notLe);
        ints("0 > n", Main::zeroGt, Main::valueGt, Main::notGt);
        ints("0 >= n", Main::zeroGe, Main::valueGe, Main::notGe, Main::literalGe);
        ints("0 == n, 0 != n", Main::zeroEq, Main::zeroNe);
        ints("n ? 0", Main::ltZero, Main::leZero, Main::gtZero, Main::geZero, Main::eqZero, Main::neZero);
        ints("5", Main::fiveLt, Main::fiveGe, Main::ltFive, Main::geFive);
        ints("0 ? 0", Main::bothLt, Main::bothLe);
        ints("char", n -> charLt((char) n), n -> charGe((char) n), n -> charGtZero((char) n), n -> aLe((char) n), n -> gtA((char) n));
        ints("byte", n -> byteLt((byte) n), n -> byteGe((byte) n), n -> byteLeZero((byte) n), n -> minusFiveGt((byte) n));
        ints("short", n -> shortLe((short) n), n -> shortGt((short) n));
        ints("boolean", n -> falseEq(n > 0), n -> falseNe(n > 0), n -> eqFalse(n > 0), n -> trueEq(n > 0));
        objects("null == o", Main::nullEq);
        objects("null != o", Main::nullNe);
        objects("o == null", Main::eqNull);
        objects("o != null", Main::neNull);
        longs("long", Main::longLt, Main::longLe, Main::longGt, Main::longGe, Main::longEq, Main::longNe, Main::ltLong, Main::geLong, Main::compareGe);
        doubles("float", d -> floatLt((float) d), d -> floatLe((float) d), d -> floatGt((float) d), d -> floatGe((float) d), d -> floatEq((float) d),
                d -> floatNe((float) d), d -> floatNotLt((float) d), d -> floatNotGe((float) d), d -> ltFloat((float) d), d -> geFloat((float) d));
        doubles("double", Main::doubleLt, Main::doubleLe, Main::doubleGt, Main::doubleGe, Main::doubleEq, Main::doubleNe, Main::doubleNotLe, Main::doubleNotGt,
                Main::leDouble, Main::gtDouble, Main::compareLt);
        numbers("first round", Main::once, Main::onceUp, Main::onceDown, Main::onceDownTo, Main::onceWhile, Main::first);
        numbers("loops", Main::around, Main::count, Main::countDown);
        numbers("choice", Main::most, Main::least, Main::between);
        numbers("n / 0", Main::divided, Main::dividedDown);
    }
}
