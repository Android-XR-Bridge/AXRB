package android.util;

import java.io.IOException;
import java.io.InvalidObjectException;
import java.io.ObjectInputStream;

/** A fraction of two ints in its lowest terms; with 0 below the line it is an infinity or, over 0, NaN. */
public final class Rational extends Number implements Comparable<Rational> {
    public static final Rational NaN = new Rational(0, 0);
    public static final Rational POSITIVE_INFINITY = new Rational(1, 0);
    public static final Rational NEGATIVE_INFINITY = new Rational(-1, 0);
    public static final Rational ZERO = new Rational(0, 1);

    // The serialized form is Android's.
    private static final long serialVersionUID = 1L;

    private final int mNumerator;
    private final int mDenominator;

    public Rational(int numerator, int denominator) {
        if (denominator < 0) {
            numerator = -numerator;
            denominator = -denominator;
        }
        final int divisor = denominator == 0 || numerator == 0 ? 0 : divisor(numerator, denominator);
        mNumerator = divisor == 0 ? Integer.signum(numerator) : numerator / divisor;
        mDenominator = divisor == 0 ? denominator == 0 ? 0 : 1 : denominator / divisor;
    }

    /** The greatest that both can be divided by. */
    private static int divisor(int a, int b) {
        while (b != 0) {
            final int rest = a % b;
            a = b;
            b = rest;
        }
        return Math.abs(a);
    }

    public int getNumerator() {
        return mNumerator;
    }

    public int getDenominator() {
        return mDenominator;
    }

    public boolean isNaN() {
        return mNumerator == 0 && mDenominator == 0;
    }

    public boolean isInfinite() {
        return mNumerator != 0 && mDenominator == 0;
    }

    public boolean isFinite() {
        return mDenominator != 0;
    }

    public boolean isZero() {
        return mNumerator == 0 && mDenominator != 0;
    }

    @Override
    public double doubleValue() {
        return (double) mNumerator / mDenominator;
    }

    @Override
    public float floatValue() {
        return (float) mNumerator / mDenominator;
    }

    @Override
    public int intValue() {
        return mDenominator != 0 ? mNumerator / mDenominator : (int) doubleValue();
    }

    @Override
    public long longValue() {
        return mDenominator != 0 ? mNumerator / mDenominator : (long) doubleValue();
    }

    @Override
    public short shortValue() {
        return (short) intValue();
    }

    @Override
    public boolean equals(Object obj) {
        return obj instanceof Rational && ((Rational) obj).mNumerator == mNumerator && ((Rational) obj).mDenominator == mDenominator;
    }

    @Override
    public int hashCode() {
        return Integer.rotateLeft(mNumerator, 16) ^ mDenominator;
    }

    /** NaN comes behind all other values, positive infinity included. */
    @Override
    public int compareTo(Rational another) {
        if (mDenominator == 0 || another.mDenominator == 0) return Double.compare(doubleValue(), another.doubleValue());
        return Long.compare((long) mNumerator * another.mDenominator, (long) another.mNumerator * mDenominator);
    }

    @Override
    public String toString() {
        return mDenominator != 0 ? mNumerator + "/" + mDenominator : Double.toString(doubleValue());
    }

    /** Reads "3/4", "3:4", "NaN", "Infinity" and "-Infinity". */
    public static Rational parseRational(String string) throws NumberFormatException {
        switch (string) {
            case "NaN":
                return NaN;
            case "Infinity":
                return POSITIVE_INFINITY;
            case "-Infinity":
                return NEGATIVE_INFINITY;
        }
        int middle = string.indexOf(':');
        if (middle < 0) middle = string.indexOf('/');
        try {
            if (middle >= 0) return new Rational(Integer.parseInt(string.substring(0, middle)), Integer.parseInt(string.substring(middle + 1)));
        } catch (NumberFormatException e) {
            // Reported with the whole text.
        }
        throw new NumberFormatException("Invalid Rational: \"" + string + "\"");
    }

    private void readObject(ObjectInputStream in) throws IOException, ClassNotFoundException {
        in.defaultReadObject();
        final boolean reduced = mDenominator == 0 ? mNumerator == Integer.signum(mNumerator)
                : mNumerator == 0 ? mDenominator == 1 : divisor(mNumerator, mDenominator) <= 1;
        if (!reduced) throw new InvalidObjectException("Rational must be deserialized from a reduced form");
    }
}
