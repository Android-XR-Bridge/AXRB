package android.animation;

/** A value at a time of an animation, and the pace on the way to it. Without a value, the target's own counts. */
public abstract class Keyframe implements Cloneable {
    private float mFraction;
    private TimeInterpolator mInterpolator;
    /** Whether the value came from the target, so that the next start asks again. */
    boolean mFromTarget;

    public static Keyframe ofInt(float fraction, int value) {
        return new Holder(int.class, fraction, value);
    }

    public static Keyframe ofInt(float fraction) {
        return new Holder(int.class, fraction, null);
    }

    public static Keyframe ofFloat(float fraction, float value) {
        return new Holder(float.class, fraction, value);
    }

    public static Keyframe ofFloat(float fraction) {
        return new Holder(float.class, fraction, null);
    }

    public static Keyframe ofObject(float fraction, Object value) {
        return new Holder(value != null ? value.getClass() : Object.class, fraction, value);
    }

    public static Keyframe ofObject(float fraction) {
        return ofObject(fraction, null);
    }

    public abstract boolean hasValue();

    public abstract Object getValue();

    public abstract void setValue(Object value);

    public abstract Class getType();

    @Override
    public abstract Keyframe clone();

    final Keyframe copy() {
        try {
            return (Keyframe) super.clone();
        } catch (CloneNotSupportedException e) {
            throw new AssertionError(e);
        }
    }

    public float getFraction() {
        return mFraction;
    }

    public void setFraction(float fraction) {
        mFraction = fraction;
    }

    public TimeInterpolator getInterpolator() {
        return mInterpolator;
    }

    public void setInterpolator(TimeInterpolator interpolator) {
        mInterpolator = interpolator;
    }

    private static final class Holder extends Keyframe {
        private final Class mType;
        private Object mValue;

        Holder(Class type, float fraction, Object value) {
            mType = type;
            mValue = value;
            setFraction(fraction);
        }

        @Override
        public boolean hasValue() {
            return mValue != null;
        }

        @Override
        public Object getValue() {
            if (mValue != null || !mType.isPrimitive()) return mValue;
            return mType == int.class ? (Object) 0 : (Object) 0f;
        }

        /** A number of another type changes nothing, as on Android. */
        @Override
        public void setValue(Object value) {
            if (mType == int.class && !(value instanceof Integer) || mType == float.class && !(value instanceof Float)) return;
            mValue = value;
        }

        @Override
        public Class getType() {
            return mType;
        }

        @Override
        public Keyframe clone() {
            return copy();
        }
    }
}
