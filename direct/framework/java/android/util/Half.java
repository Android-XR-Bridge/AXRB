package android.util;

/**
 * A 16 bit floating point number (IEEE 754 binary16), as graphics uses it.
 * The static methods work on its bits in a short. All of its values are
 * floats as well, so this computes with those.
 */
public final class Half extends Number implements Comparable<Half> {
    public static final int SIZE = 16;
    public static final short EPSILON = (short) 0x1400;
    public static final int MAX_EXPONENT = 15;
    public static final int MIN_EXPONENT = -14;
    public static final short LOWEST_VALUE = (short) 0xfbff;
    public static final short MAX_VALUE = (short) 0x7bff;
    public static final short MIN_NORMAL = (short) 0x0400;
    public static final short MIN_VALUE = (short) 0x0001;
    public static final short NaN = (short) 0x7e00;
    public static final short NEGATIVE_INFINITY = (short) 0xfc00;
    public static final short NEGATIVE_ZERO = (short) 0x8000;
    public static final short POSITIVE_INFINITY = (short) 0x7c00;
    public static final short POSITIVE_ZERO = (short) 0x0000;

    private final short mValue;

    public Half(short value) {
        mValue = value;
    }

    public Half(float value) {
        mValue = toHalf(value);
    }

    public Half(double value) {
        mValue = toHalf((float) value);
    }

    public Half(String value) throws NumberFormatException {
        mValue = parseHalf(value);
    }

    public static Half valueOf(short h) {
        return new Half(h);
    }

    public static Half valueOf(float f) {
        return new Half(f);
    }

    public static Half valueOf(String s) {
        return new Half(s);
    }

    public short halfValue() {
        return mValue;
    }

    @Override
    public byte byteValue() {
        return (byte) floatValue();
    }

    @Override
    public short shortValue() {
        return (short) floatValue();
    }

    @Override
    public int intValue() {
        return (int) floatValue();
    }

    @Override
    public long longValue() {
        return (long) floatValue();
    }

    @Override
    public float floatValue() {
        return toFloat(mValue);
    }

    @Override
    public double doubleValue() {
        return floatValue();
    }

    public boolean isNaN() {
        return isNaN(mValue);
    }

    @Override
    public boolean equals(Object o) {
        return o instanceof Half && halfToIntBits(((Half) o).mValue) == halfToIntBits(mValue);
    }

    @Override
    public int hashCode() {
        return hashCode(mValue);
    }

    @Override
    public String toString() {
        return toString(mValue);
    }

    @Override
    public int compareTo(Half h) {
        return compare(mValue, h.mValue);
    }

    // --- bits --------------------------------------------------------------------

    /** The nearest value; of two that are equally near the one whose last bit is 0. */
    public static short toHalf(float f) {
        return f != f ? (short) (Float.floatToRawIntBits(f) >>> 16 & 0x8000 | NaN) : Float.floatToFloat16(f);
    }

    public static float toFloat(short h) {
        return Float.float16ToFloat(h);
    }

    /** The bits, with one value for all NaNs. */
    public static short halfToShortBits(short h) {
        return isNaN(h) ? NaN : h;
    }

    public static int halfToIntBits(short h) {
        return halfToShortBits(h) & 0xffff;
    }

    public static int halfToRawIntBits(short h) {
        return h & 0xffff;
    }

    public static short intBitsToHalf(int bits) {
        return (short) bits;
    }

    public static int getSign(short h) {
        return h < 0 ? -1 : 1;
    }

    public static int getExponent(short h) {
        return (h >> 10 & 0x1f) - 15;
    }

    public static int getSignificand(short h) {
        return h & 0x3ff;
    }

    public static short abs(short h) {
        return (short) (h & 0x7fff);
    }

    public static short copySign(short magnitude, short sign) {
        return (short) (sign & 0x8000 | magnitude & 0x7fff);
    }

    public static boolean isNaN(short h) {
        return (h & 0x7fff) > 0x7c00;
    }

    public static boolean isInfinite(short h) {
        return (h & 0x7fff) == 0x7c00;
    }

    public static boolean isNormalized(short h) {
        return (h & 0x7c00) != 0 && (h & 0x7c00) != 0x7c00;
    }

    // --- arithmetic --------------------------------------------------------------

    public static short round(short h) {
        return isNaN(h) ? (short) (h | NaN) : toHalf((float) Math.rint(toFloat(h)));
    }

    public static short ceil(short h) {
        return isNaN(h) ? (short) (h | NaN) : toHalf((float) Math.ceil(toFloat(h)));
    }

    public static short floor(short h) {
        return isNaN(h) ? (short) (h | NaN) : toHalf((float) Math.floor(toFloat(h)));
    }

    public static short trunc(short h) {
        return isNaN(h) ? h : h < 0 ? ceil(h) : floor(h);
    }

    public static short min(short x, short y) {
        return isNaN(x) || isNaN(y) ? NaN : toHalf(Math.min(toFloat(x), toFloat(y)));
    }

    public static short max(short x, short y) {
        return isNaN(x) || isNaN(y) ? NaN : toHalf(Math.max(toFloat(x), toFloat(y)));
    }

    public static boolean less(short x, short y) {
        return toFloat(x) < toFloat(y);
    }

    public static boolean lessEquals(short x, short y) {
        return toFloat(x) <= toFloat(y);
    }

    public static boolean greater(short x, short y) {
        return toFloat(x) > toFloat(y);
    }

    public static boolean greaterEquals(short x, short y) {
        return toFloat(x) >= toFloat(y);
    }

    public static boolean equals(short x, short y) {
        return toFloat(x) == toFloat(y);
    }

    /** As Float.compare: -0 comes before 0, and NaN behind everything else. */
    public static int compare(short x, short y) {
        return Float.compare(toFloat(x), toFloat(y));
    }

    public static int hashCode(short h) {
        return halfToIntBits(h);
    }

    // --- text --------------------------------------------------------------------

    public static short parseHalf(String s) throws NumberFormatException {
        return toHalf(Float.parseFloat(s));
    }

    public static String toString(short h) {
        return Float.toString(toFloat(h));
    }

    /** Like Float.toHexString, but with Android's digits: the significand's ten bits as one number. */
    public static String toHexString(short h) {
        if (isNaN(h)) return "NaN";
        final String sign = h < 0 ? "-" : "";
        if (isInfinite(h)) return sign + "Infinity";
        if (abs(h) == 0) return sign + "0x0.0p0";
        String digits = Integer.toHexString(getSignificand(h));
        if (digits.endsWith("00")) digits = digits.substring(0, 1);
        return isNormalized(h) ? sign + "0x1." + digits + "p" + getExponent(h) : sign + "0x0." + digits + "p-14";
    }
}
