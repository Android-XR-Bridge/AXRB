package android.graphics;

import java.util.Arrays;
import java.util.function.DoubleUnaryOperator;

/**
 * What the numbers of a colour mean: the named RGB spaces and ones an
 * application makes, with the conversion between them. The named ones that are
 * not RGB (XYZ, L*a*b*, Oklab) and the two of HDR video (HLG, PQ) are missing;
 * get gives null for them.
 */
public abstract class ColorSpace {
    // White points as xy.
    public static final float[] ILLUMINANT_A = {0.44757f, 0.40745f};
    public static final float[] ILLUMINANT_B = {0.34842f, 0.35161f};
    public static final float[] ILLUMINANT_C = {0.31006f, 0.31616f};
    public static final float[] ILLUMINANT_D50 = {0.34567f, 0.35850f};
    public static final float[] ILLUMINANT_D55 = {0.33242f, 0.34743f};
    public static final float[] ILLUMINANT_D60 = {0.32168f, 0.33767f};
    public static final float[] ILLUMINANT_D65 = {0.31271f, 0.32902f};
    public static final float[] ILLUMINANT_D75 = {0.29902f, 0.31485f};
    public static final float[] ILLUMINANT_E = {0.33333f, 0.33333f};
    public static final int MIN_ID = -1;
    public static final int MAX_ID = 63;

    /** The order is the public ids of the spaces, which are also in every colour packed into a long. */
    public enum Named {
        SRGB, LINEAR_SRGB, EXTENDED_SRGB, LINEAR_EXTENDED_SRGB, BT709, BT2020, DCI_P3, DISPLAY_P3, NTSC_1953, SMPTE_C,
        ADOBE_RGB, PRO_PHOTO_RGB, ACES, ACESCG, CIE_XYZ, CIE_LAB, BT2020_HLG, BT2020_PQ, OK_LAB, DISPLAY_BT2020
    }

    public enum RenderIntent {
        PERCEPTUAL, RELATIVE, SATURATION, ABSOLUTE
    }

    public enum Model {
        RGB(3), XYZ(3), LAB(3), CMYK(4);

        private final int mComponents;

        Model(int components) {
            mComponents = components;
        }

        public int getComponentCount() {
            return mComponents;
        }
    }

    private final String mName;
    private final Model mModel;
    private final int mId;

    ColorSpace(String name, Model model, int id) {
        if (name == null || name.isEmpty()) {
            throw new IllegalArgumentException("The name of a color space cannot be null and must contain "
                    + "at least 1 character");
        }
        mName = name;
        mModel = model;
        mId = id;
    }

    public static ColorSpace get(Named name) {
        return Spaces.NAMED[name.ordinal()];
    }

    static ColorSpace get(int id) {
        final ColorSpace space = id >= 0 && id < Spaces.NAMED.length ? Spaces.NAMED[id] : null;
        if (space == null) throw new IllegalArgumentException("Invalid ID: " + id);
        return space;
    }

    public static Connector connect(ColorSpace source) {
        return connect(source, get(Named.SRGB));
    }

    public static Connector connect(ColorSpace source, RenderIntent intent) {
        return connect(source, get(Named.SRGB), intent);
    }

    public static Connector connect(ColorSpace source, ColorSpace destination) {
        return connect(source, destination, RenderIntent.PERCEPTUAL);
    }

    public static Connector connect(ColorSpace source, ColorSpace destination, RenderIntent intent) {
        return new Connector((Rgb) source, (Rgb) destination, intent);
    }

    public String getName() {
        return mName;
    }

    public int getId() {
        return mId;
    }

    public Model getModel() {
        return mModel;
    }

    public int getComponentCount() {
        return mModel.getComponentCount();
    }

    public boolean isSrgb() {
        return false;
    }

    public abstract boolean isWideGamut();

    public abstract float getMinValue(int component);

    public abstract float getMaxValue(int component);

    public abstract float[] toXyz(float[] v);

    public abstract float[] fromXyz(float[] v);

    public float[] toXyz(float r, float g, float b) {
        return toXyz(new float[] {r, g, b});
    }

    public float[] fromXyz(float x, float y, float z) {
        return fromXyz(new float[] {x, y, z});
    }

    @Override
    public String toString() {
        return mName + " (id=" + mId + ", model=" + mModel + ")";
    }

    @Override
    public boolean equals(Object o) {
        if (o == null || o.getClass() != getClass()) return false;
        final ColorSpace other = (ColorSpace) o;
        return mId == other.mId && mName.equals(other.mName) && mModel == other.mModel;
    }

    @Override
    public int hashCode() {
        return 31 * mName.hashCode() + mId;
    }

    /** An RGB space: where its three primaries and its white are, and how its values are encoded. */
    public static class Rgb extends ColorSpace {
        /** The encoded value x means (a * x + b)^g + e from d on, and c * x + f below. */
        public static class TransferParameters {
            public final double a;
            public final double b;
            public final double c;
            public final double d;
            public final double e;
            public final double f;
            public final double g;

            public TransferParameters(double a, double b, double c, double d, double g) {
                this(a, b, c, d, 0, 0, g);
            }

            public TransferParameters(double a, double b, double c, double d, double e, double f, double g) {
                if (Double.isNaN(a + b + c + d + e + f + g)) {
                    throw new IllegalArgumentException("Parameters cannot be NaN");
                }
                if (d < 0 || d > 1 + Math.ulp(1f)) {
                    throw new IllegalArgumentException("Parameter d must be in the range [0..1], was " + d);
                }
                if ((a == 0 || g == 0) && (d == 0 || c == 0) || d >= 1 && c == 0) {
                    throw new IllegalArgumentException("The transfer function is constant");
                }
                if (a < 0 || c < 0 || g < 0) {
                    throw new IllegalArgumentException("The transfer function must be positive or increasing");
                }
                this.a = a;
                this.b = b;
                this.c = c;
                this.d = d;
                this.e = e;
                this.f = f;
                this.g = g;
            }

            double toLinear(double x) {
                return x >= d ? Math.pow(a * x + b, g) + e : c * x + f;
            }

            double fromLinear(double x) {
                return x >= d * c ? (Math.pow(x - e, 1 / g) - b) / a : (x - f) / c;
            }

            private double[] values() {
                return new double[] {a, b, c, d, e, f, g};
            }

            @Override
            public boolean equals(Object o) {
                return o instanceof TransferParameters && Arrays.equals(values(), ((TransferParameters) o).values());
            }

            @Override
            public int hashCode() {
                return Arrays.hashCode(values());
            }
        }

        private final float[] mPrimaries;
        private final float[] mWhitePoint;
        /** From linear RGB to XYZ and back; matrices are column by column, as the API gives them. */
        private final float[] mTransform;
        private final float[] mInverse;
        private final DoubleUnaryOperator mOetf;
        private final DoubleUnaryOperator mEotf;
        private final float mMin;
        private final float mMax;
        private final TransferParameters mParameters;

        public Rgb(String name, float[] primaries, float[] whitePoint, TransferParameters function) {
            this(name, primaries, whitePoint, function, MIN_ID);
        }

        public Rgb(String name, float[] primaries, float[] whitePoint, double gamma) {
            this(name, primaries, whitePoint, gamma, 0, 1, MIN_ID);
        }

        public Rgb(String name, float[] primaries, float[] whitePoint, DoubleUnaryOperator oetf,
                DoubleUnaryOperator eotf, float min, float max) {
            this(name, primaries, whitePoint, oetf, eotf, min, max, null, MIN_ID);
        }

        Rgb(String name, float[] primaries, float[] whitePoint, TransferParameters function, int id) {
            this(name, primaries, whitePoint, function::fromLinear, function::toLinear, 0, 1, function, id);
        }

        Rgb(String name, float[] primaries, float[] whitePoint, double gamma, float min, float max, int id) {
            this(name, primaries, whitePoint,
                    gamma == 1 ? DoubleUnaryOperator.identity() : x -> Math.pow(Math.max(x, 0), 1 / gamma),
                    gamma == 1 ? DoubleUnaryOperator.identity() : x -> Math.pow(Math.max(x, 0), gamma),
                    min, max, new TransferParameters(1, 0, 0, 0, gamma), id);
        }

        Rgb(String name, float[] primaries, float[] whitePoint, DoubleUnaryOperator oetf, DoubleUnaryOperator eotf,
                float min, float max, TransferParameters parameters, int id) {
            super(name, Model.RGB, id);
            if (primaries == null || primaries.length != 6 && primaries.length != 9) {
                throw new IllegalArgumentException("The color space's primaries must be defined as an array of "
                        + "6 floats in xyY or 9 floats in XYZ");
            }
            if (whitePoint == null || whitePoint.length != 2 && whitePoint.length != 3) {
                throw new IllegalArgumentException("The color space's white point must be defined as an array of "
                        + "2 floats in xyY or 3 float in XYZ");
            }
            if (oetf == null || eotf == null) {
                throw new IllegalArgumentException("The transfer functions of a color space cannot be null");
            }
            if (min >= max) {
                throw new IllegalArgumentException("Invalid range: min=" + min + ", max=" + max
                        + "; min must be strictly < max");
            }
            mPrimaries = xy(primaries, 3);
            mWhitePoint = xy(whitePoint, 1);
            mOetf = oetf;
            mEotf = eotf;
            mMin = min;
            mMax = max;
            mParameters = parameters;

            // The XYZ of each primary, scaled so that the three together are the white.
            final float[] matrix = new float[9];
            for (int i = 0; i < 3; i++) System.arraycopy(xyz(mPrimaries, 2 * i), 0, matrix, 3 * i, 3);
            final float[] scale = multiply(inverse(matrix), xyz(mWhitePoint, 0));
            for (int i = 0; i < 9; i++) matrix[i] *= scale[i / 3];
            mTransform = matrix;
            mInverse = inverse(matrix);
        }

        /** Points in xy, from xy or from XYZ. */
        private static float[] xy(float[] points, int count) {
            if (points.length == 2 * count) return points.clone();
            final float[] xy = new float[2 * count];
            for (int i = 0; i < count; i++) {
                final float sum = points[3 * i] + points[3 * i + 1] + points[3 * i + 2];
                xy[2 * i] = points[3 * i] / sum;
                xy[2 * i + 1] = points[3 * i + 1] / sum;
            }
            return xy;
        }

        public float[] getWhitePoint() {
            return mWhitePoint.clone();
        }

        public float[] getPrimaries() {
            return mPrimaries.clone();
        }

        public float[] getTransform() {
            return mTransform.clone();
        }

        public float[] getInverseTransform() {
            return mInverse.clone();
        }

        public float[] getWhitePoint(float[] into) {
            return copy(mWhitePoint, into);
        }

        public float[] getPrimaries(float[] into) {
            return copy(mPrimaries, into);
        }

        public float[] getTransform(float[] into) {
            return copy(mTransform, into);
        }

        public float[] getInverseTransform(float[] into) {
            return copy(mInverse, into);
        }

        private static float[] copy(float[] from, float[] into) {
            System.arraycopy(from, 0, into, 0, from.length);
            return into;
        }

        /** From linear to encoded, within the range of the space. */
        public DoubleUnaryOperator getOetf() {
            return x -> clamp(mOetf.applyAsDouble(x));
        }

        /** From encoded to linear. */
        public DoubleUnaryOperator getEotf() {
            return x -> mEotf.applyAsDouble(clamp(x));
        }

        /** Null if the space was made with functions of its own. */
        public TransferParameters getTransferParameters() {
            return mParameters;
        }

        private double clamp(double x) {
            return x < mMin ? mMin : x > mMax ? mMax : x;
        }

        public float[] toLinear(float r, float g, float b) {
            return toLinear(new float[] {r, g, b});
        }

        public float[] fromLinear(float r, float g, float b) {
            return fromLinear(new float[] {r, g, b});
        }

        public float[] toLinear(float[] v) {
            for (int i = 0; i < 3; i++) v[i] = (float) mEotf.applyAsDouble(clamp(v[i]));
            return v;
        }

        public float[] fromLinear(float[] v) {
            for (int i = 0; i < 3; i++) v[i] = (float) clamp(mOetf.applyAsDouble(v[i]));
            return v;
        }

        @Override
        public float[] toXyz(float[] v) {
            return copy(multiply(mTransform, toLinear(v)), v);
        }

        @Override
        public float[] fromXyz(float[] v) {
            return fromLinear(copy(multiply(mInverse, v), v));
        }

        @Override
        public float getMinValue(int component) {
            return mMin;
        }

        @Override
        public float getMaxValue(int component) {
            return mMax;
        }

        /** The space that is called so, or one that differs from it by nothing that can be seen. */
        @Override
        public boolean isSrgb() {
            if (getId() == Named.SRGB.ordinal()) return true;
            final Rgb srgb = (Rgb) get(Named.SRGB);
            if (mMin != 0 || mMax != 1 || !near(mPrimaries, srgb.mPrimaries)
                    || !near(mWhitePoint, srgb.mWhitePoint)) {
                return false;
            }
            for (int i = 0; i < 256; i++) {
                final double x = i / 255.0;
                if (Math.abs(mOetf.applyAsDouble(x) - srgb.mOetf.applyAsDouble(x)) > 1e-3
                        || Math.abs(mEotf.applyAsDouble(x) - srgb.mEotf.applyAsDouble(x)) > 1e-3) {
                    return false;
                }
            }
            return true;
        }

        /** All of sRGB and more than nine tenths of NTSC 1953, or values beyond 0 and 1. */
        @Override
        public boolean isWideGamut() {
            if (mMin < 0 && mMax > 1) return true;
            if (area(mPrimaries) / area(Spaces.NTSC) <= 0.9f) return false;
            for (int i = 0; i < 6; i += 2) if (!contains(Spaces.SRGB[i], Spaces.SRGB[i + 1])) return false;
            return true;
        }

        private static float area(float[] p) {
            return Math.abs((p[2] - p[0]) * (p[5] - p[1]) - (p[4] - p[0]) * (p[3] - p[1])) / 2;
        }

        /** Whether the triangle of the primaries has the point, inside or on an edge. */
        private boolean contains(float x, float y) {
            boolean left = false;
            boolean right = false;
            for (int i = 0; i < 6; i += 2) {
                final float ax = mPrimaries[i];
                final float ay = mPrimaries[i + 1];
                final float side = (mPrimaries[(i + 2) % 6] - ax) * (y - ay) - (mPrimaries[(i + 3) % 6] - ay) * (x - ax);
                left |= side > 1e-6f;
                right |= side < -1e-6f;
            }
            return !(left && right);
        }

        @Override
        public boolean equals(Object o) {
            if (o == this) return true;
            if (!super.equals(o)) return false;
            final Rgb other = (Rgb) o;
            return mMin == other.mMin && mMax == other.mMax && Arrays.equals(mWhitePoint, other.mWhitePoint)
                    && Arrays.equals(mPrimaries, other.mPrimaries)
                    && (mParameters != null ? mParameters.equals(other.mParameters)
                            : other.mParameters == null && mOetf.equals(other.mOetf) && mEotf.equals(other.mEotf));
        }

        @Override
        public int hashCode() {
            return 31 * (31 * super.hashCode() + Arrays.hashCode(mPrimaries)) + Arrays.hashCode(mWhitePoint);
        }
    }

    /** Converts colours from one space to another. */
    public static class Connector {
        // The change of white (Bradford's method) goes over D50, as in ICC profiles.
        private static final float[] D50 = {0.964212f, 1, 0.825188f};
        private static final float[] BRADFORD =
                {0.8951f, -0.7502f, 0.0389f, 0.2664f, 1.7135f, -0.0685f, -0.1614f, 0.0367f, 1.0296f};

        private final Rgb mSource;
        private final Rgb mDestination;
        private final RenderIntent mIntent;
        /** From linear to linear; null if there is nothing to convert. */
        private final float[] mTransform;

        Connector(Rgb source, Rgb destination, RenderIntent intent) {
            mSource = source;
            mDestination = destination;
            final boolean same = source.equals(destination);
            mIntent = same ? RenderIntent.RELATIVE : intent;
            if (same) {
                mTransform = null;
            } else if (near(source.mWhitePoint, destination.mWhitePoint)) {
                mTransform = multiply(destination.mInverse, source.mTransform);
            } else {
                float[] from = underD50(source);
                if (intent == RenderIntent.ABSOLUTE) {
                    final float[] white = whiteForAbsolute(source);
                    final float[] other = whiteForAbsolute(destination);
                    for (int i = 0; i < 3; i++) white[i] /= other[i];
                    from = scaleRows(white, from);
                }
                mTransform = multiply(inverse(underD50(destination)), from);
            }
        }

        private static float[] underD50(Rgb space) {
            if (near(space.mWhitePoint, ILLUMINANT_D50)) return space.mTransform;
            final float[] from = multiply(BRADFORD, xyz(space.mWhitePoint, 0));
            final float[] to = multiply(BRADFORD, D50);
            for (int i = 0; i < 3; i++) to[i] /= from[i];
            return multiply(multiply(inverse(BRADFORD), scaleRows(to, BRADFORD)), space.mTransform);
        }

        /** Android has gone through Bradford's matrix with this already, unless the white is D50. */
        private static float[] whiteForAbsolute(Rgb space) {
            final float[] white = xyz(space.mWhitePoint, 0);
            return near(space.mWhitePoint, ILLUMINANT_D50) ? white : multiply(BRADFORD, white);
        }

        private static float[] scaleRows(float[] by, float[] matrix) {
            final float[] scaled = new float[9];
            for (int i = 0; i < 9; i++) scaled[i] = by[i % 3] * matrix[i];
            return scaled;
        }

        public ColorSpace getSource() {
            return mSource;
        }

        public ColorSpace getDestination() {
            return mDestination;
        }

        public RenderIntent getRenderIntent() {
            return mIntent;
        }

        public float[] transform(float r, float g, float b) {
            return transform(new float[] {r, g, b});
        }

        public float[] transform(float[] v) {
            if (mTransform == null) return v;
            System.arraycopy(multiply(mTransform, mSource.toLinear(v)), 0, v, 0, 3);
            return mDestination.fromLinear(v);
        }
    }

    private static boolean near(float[] a, float[] b) {
        for (int i = 0; i < a.length; i++) if (Math.abs(a[i] - b[i]) > 1e-3f) return false;
        return true;
    }

    /** The XYZ, with a luminance of 1, of a point in xy. */
    private static float[] xyz(float[] xy, int at) {
        final float x = xy[at];
        final float y = xy[at + 1];
        return new float[] {x / y, 1, (1 - x - y) / y};
    }

    /** A matrix with a matrix or, for three numbers, with a vector; column by column. */
    private static float[] multiply(float[] a, float[] b) {
        final float[] product = new float[b.length / 3 * 3];
        for (int i = 0; i < product.length; i++) {
            final int row = i % 3;
            final int column = i - row;
            product[i] = a[row] * b[column] + a[3 + row] * b[column + 1] + a[6 + row] * b[column + 2];
        }
        return product;
    }

    private static float[] inverse(float[] m) {
        final float[] inverse = new float[9];
        for (int i = 0; i < 9; i++) {
            // The cofactor of the element across the diagonal; the wrap-around takes care of its sign.
            final int r1 = (i / 3 + 1) % 3;
            final int r2 = (i / 3 + 2) % 3;
            final int c1 = (i % 3 + 1) % 3;
            final int c2 = (i % 3 + 2) % 3;
            inverse[i] = m[r1 + 3 * c1] * m[r2 + 3 * c2] - m[r1 + 3 * c2] * m[r2 + 3 * c1];
        }
        final float determinant = m[0] * inverse[0] + m[3] * inverse[1] + m[6] * inverse[2];
        for (int i = 0; i < 9; i++) inverse[i] /= determinant;
        return inverse;
    }

    /** Made when the first one is asked for. */
    private static final class Spaces {
        static final float[] SRGB = {0.64f, 0.33f, 0.3f, 0.6f, 0.15f, 0.06f};
        static final float[] NTSC = {0.67f, 0.33f, 0.21f, 0.71f, 0.14f, 0.08f};
        private static final float[] P3 = {0.68f, 0.32f, 0.265f, 0.69f, 0.15f, 0.06f};
        private static final float[] BT2020 = {0.708f, 0.292f, 0.17f, 0.797f, 0.131f, 0.046f};
        private static final Rgb.TransferParameters SRGB_CURVE =
                new Rgb.TransferParameters(1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045, 2.4);
        private static final Rgb.TransferParameters VIDEO_CURVE =
                new Rgb.TransferParameters(1 / 1.099, 0.099 / 1.099, 1 / 4.5, 0.081, 1 / 0.45);

        static final ColorSpace[] NAMED = new ColorSpace[Named.values().length];

        static {
            curve(Named.SRGB, "sRGB IEC61966-2.1", SRGB, ILLUMINANT_D65, SRGB_CURVE);
            gamma(Named.LINEAR_SRGB, "sRGB IEC61966-2.1 (Linear)", SRGB, ILLUMINANT_D65, 1, 0, 1);
            // The curve of sRGB, and its mirror image below 0.
            put(new Rgb("scRGB-nl IEC 61966-2-2:2003", SRGB, ILLUMINANT_D65,
                    x -> Math.copySign(SRGB_CURVE.fromLinear(Math.abs(x)), x),
                    x -> Math.copySign(SRGB_CURVE.toLinear(Math.abs(x)), x),
                    -0.799f, 2.399f, SRGB_CURVE, Named.EXTENDED_SRGB.ordinal()));
            gamma(Named.LINEAR_EXTENDED_SRGB, "scRGB IEC 61966-2-2:2003", SRGB, ILLUMINANT_D65, 1, -0.5f, 7.499f);
            curve(Named.BT709, "Rec. ITU-R BT.709-5", SRGB, ILLUMINANT_D65, VIDEO_CURVE);
            curve(Named.BT2020, "Rec. ITU-R BT.2020-1", BT2020, ILLUMINANT_D65,
                    new Rgb.TransferParameters(1 / 1.0993, 0.0993 / 1.0993, 1 / 4.5, 0.08145, 1 / 0.45));
            gamma(Named.DCI_P3, "SMPTE RP 431-2-2007 DCI (P3)", P3, new float[] {0.314f, 0.351f}, 2.6, 0, 1);
            curve(Named.DISPLAY_P3, "Display P3", P3, ILLUMINANT_D65, SRGB_CURVE);
            curve(Named.NTSC_1953, "NTSC (1953)", NTSC, ILLUMINANT_C, VIDEO_CURVE);
            curve(Named.SMPTE_C, "SMPTE-C RGB", new float[] {0.63f, 0.34f, 0.31f, 0.595f, 0.155f, 0.07f},
                    ILLUMINANT_D65, VIDEO_CURVE);
            gamma(Named.ADOBE_RGB, "Adobe RGB (1998)", new float[] {0.64f, 0.33f, 0.21f, 0.71f, 0.15f, 0.06f},
                    ILLUMINANT_D65, 2.2, 0, 1);
            curve(Named.PRO_PHOTO_RGB, "ROMM RGB ISO 22028-2:2013",
                    new float[] {0.7347f, 0.2653f, 0.1596f, 0.8404f, 0.0366f, 0.0001f}, ILLUMINANT_D50,
                    new Rgb.TransferParameters(1, 0, 1 / 16.0, 0.031248, 1.8));
            gamma(Named.ACES, "SMPTE ST 2065-1:2012 ACES",
                    new float[] {0.7347f, 0.2653f, 0, 1, 0.0001f, -0.077f}, ILLUMINANT_D60, 1, -65504, 65504);
            gamma(Named.ACESCG, "Academy S-2014-004 ACEScg",
                    new float[] {0.713f, 0.293f, 0.165f, 0.83f, 0.128f, 0.044f}, ILLUMINANT_D60, 1, -65504, 65504);
            curve(Named.DISPLAY_BT2020, "Display BT. 2020", BT2020, ILLUMINANT_D65, SRGB_CURVE);
        }

        private static void curve(Named name, String text, float[] primaries, float[] white,
                Rgb.TransferParameters curve) {
            put(new Rgb(text, primaries, white, curve, name.ordinal()));
        }

        private static void gamma(Named name, String text, float[] primaries, float[] white, double gamma,
                float min, float max) {
            put(new Rgb(text, primaries, white, gamma, min, max, name.ordinal()));
        }

        private static void put(ColorSpace space) {
            NAMED[space.getId()] = space;
        }
    }
}
