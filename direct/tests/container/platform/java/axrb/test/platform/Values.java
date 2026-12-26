package axrb.test.platform;

import static axrb.test.platform.MainActivity.fails;
import static axrb.test.platform.MainActivity.same;

import android.util.Half;
import android.util.Log;
import android.util.LogPrinter;
import android.util.PrintWriterPrinter;
import android.util.Printer;
import android.util.Range;
import android.util.Rational;
import android.util.StringBuilderPrinter;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.ObjectInputStream;
import java.io.ObjectOutputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.util.Arrays;

/** Small classes of android.util: Rational, Range, Half and the printers. */
final class Values {
    private Values() {}

    static void run() throws Exception {
        rational();
        range();
        half();
        printers();
    }

    private static void rational() throws Exception {
        final Rational screen = new Rational(1920, -1080);
        same(screen.getNumerator() + " " + screen.getDenominator() + " " + screen, "-16 9 -16/9");
        same(screen.doubleValue(), -16 / 9.0);
        same(screen.floatValue(), -16 / 9f);
        same(screen.intValue() + " " + new Rational(1, 0).intValue() + " " + new Rational(-1, 0).longValue(), "-1 " + Integer.MAX_VALUE + " " + Long.MIN_VALUE);
        same(new Rational(0, 5), Rational.ZERO);
        same(new Rational(7, 0) == Rational.POSITIVE_INFINITY || new Rational(7, 0).equals(Rational.POSITIVE_INFINITY), true);
        same(Rational.NaN.isNaN() && !Rational.NaN.isFinite() && Rational.NEGATIVE_INFINITY.isInfinite() && Rational.ZERO.isZero(), true);
        final Rational[] sorted = {Rational.NaN, new Rational(1, 2), Rational.POSITIVE_INFINITY, new Rational(1, 3), Rational.NEGATIVE_INFINITY, new Rational(Integer.MAX_VALUE, 2)};
        Arrays.sort(sorted);
        same(Arrays.toString(sorted), "[-Infinity, 1/3, 1/2, 2147483647/2, Infinity, NaN]");
        same(Rational.parseRational("30000:1001"), new Rational(30000, 1001));
        same(Rational.parseRational("NaN"), Rational.NaN);
        fails(NumberFormatException.class, () -> Rational.parseRational("1.5"));

        final ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (ObjectOutputStream out = new ObjectOutputStream(bytes)) {
            out.writeObject(screen);
        }
        same(new ObjectInputStream(new ByteArrayInputStream(bytes.toByteArray())).readObject(), screen);
    }

    private static void range() {
        final Range<Integer> rates = Range.create(30, 90);
        same(rates.contains(Range.create(30, 60)) + " " + rates.contains(Range.create(60, 120)), "true false");
        same(rates.intersect(Range.create(60, 120)), Range.create(60, 90));
        same(rates.intersect(0, 40), Range.create(30, 40));
        same(rates.intersect(0, 100) == rates, true);
        same(rates.extend(120), Range.create(30, 120));
        same(rates.extend(Range.create(15, 60)), Range.create(15, 90));
        same(rates.extend(10, 100), Range.create(10, 100));
        fails(IllegalArgumentException.class, () -> rates.intersect(100, 120));
    }

    private static void half() {
        for (Object[] c : new Object[][] {{1f, 0x3c00}, {-2f, 0xc000}, {65504f, 0x7bff}, {65520f, 0x7c00}, {0.1f, 0x2e66}, {5.9604645e-8f, 1}, {1e-9f, 0}, {Float.intBitsToFloat(0x80000000), 0x8000}, {Float.NaN, 0x7e00}}) {
            same(c[0] + " " + Integer.toHexString(Half.toHalf((Float) c[0]) & 0xffff), c[0] + " " + Integer.toHexString((Integer) c[1]));
        }
        same(Half.toFloat(Half.MAX_VALUE), 65504f);
        same(Half.toFloat(Half.MIN_VALUE), 5.9604645e-8f);
        same(new Half(0.5f).equals(Half.valueOf("0.5")), true);
        same(Half.toString(Half.round(Half.toHalf(2.5f))) + " " + Half.toString(Half.ceil(Half.toHalf(-1.5f))) + " " + Half.toString(Half.floor(Half.toHalf(-1.5f))), "2.0 -1.0 -2.0");
        same(Half.compare(Half.NEGATIVE_ZERO, Half.POSITIVE_ZERO) + " " + Half.equals(Half.NEGATIVE_ZERO, Half.POSITIVE_ZERO) + " " + Half.less(Half.NaN, Half.POSITIVE_ZERO), "-1 true false");
        same(Half.max(Half.toHalf(1), Half.toHalf(3)), Half.toHalf(3));
        same(Half.toHexString(Half.toHalf(-1.5f)), "-0x1.2p0");
    }

    private static void printers() {
        final StringBuilder text = new StringBuilder();
        final StringWriter written = new StringWriter();
        final PrintWriter writer = new PrintWriter(written);
        for (Printer p : new Printer[] {new StringBuilderPrinter(text), new PrintWriterPrinter(writer), new LogPrinter(Log.INFO, "axrb")}) p.println("printed");
        writer.flush();
        new StringBuilderPrinter(text).println("with its end\n");
        same(text.toString(), "printed\nwith its end\n");
        same(written.toString().trim(), "printed");
    }
}
