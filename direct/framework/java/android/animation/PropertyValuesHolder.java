package android.animation;

import android.graphics.Path;
import android.graphics.PointF;
import android.util.Property;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;

/** A property and the values it takes during an animation: evenly spaced ones, keyframes or points along a path. */
public class PropertyValuesHolder implements Cloneable {
    String mPropertyName;
    protected Property mProperty;
    Method mSetter = null;
    private Method mGetter = null;
    Class mValueType;
    Object[] mValues;
    private TypeEvaluator mEvaluator;
    private TypeConverter mConverter;
    private Object mAnimatedValue;

    /** Instead of mValues, which are none then: keyframes. A single value is the last of two; the first asks the target. */
    private Keyframe[] mKeyframes;
    /** Or the points of a path. */
    private PathValues mPath;
    private PointF mPoint;
    private int mPart;
    private static final int POINT = 0, X = 1, Y = 2, WHOLE_X = 3, WHOLE_Y = 4;

    private static final TypeEvaluator sIntegerEvaluator = new IntEvaluator();
    /** For int, Android rounds the way done, not the place reached: from -5 to -2 it is at -4 after half of the time. */
    private static final TypeEvaluator<Integer> sIntEvaluator = (t, from, to) -> from + (int) (t * (to - from));
    private static final TypeEvaluator sFloatEvaluator = new FloatEvaluator();

    private PropertyValuesHolder(String propertyName) {
        mPropertyName = propertyName;
    }

    private PropertyValuesHolder(Property property) {
        mProperty = property;
        if (property != null) mPropertyName = property.getName();
    }

    public static PropertyValuesHolder ofInt(String propertyName, int... values) {
        PropertyValuesHolder p = new PropertyValuesHolder(propertyName);
        p.setIntValues(values);
        return p;
    }

    public static PropertyValuesHolder ofInt(Property<?, Integer> property, int... values) {
        PropertyValuesHolder p = new PropertyValuesHolder(property);
        p.setIntValues(values);
        return p;
    }

    public static PropertyValuesHolder ofFloat(String propertyName, float... values) {
        PropertyValuesHolder p = new PropertyValuesHolder(propertyName);
        p.setFloatValues(values);
        return p;
    }

    public static PropertyValuesHolder ofFloat(Property<?, Float> property, float... values) {
        PropertyValuesHolder p = new PropertyValuesHolder(property);
        p.setFloatValues(values);
        return p;
    }

    public static PropertyValuesHolder ofObject(String propertyName, TypeEvaluator evaluator, Object... values) {
        PropertyValuesHolder p = new PropertyValuesHolder(propertyName);
        p.setObjectValues(values);
        p.setEvaluator(evaluator);
        return p;
    }

    public static <V> PropertyValuesHolder ofObject(Property property, TypeEvaluator<V> evaluator, V... values) {
        PropertyValuesHolder p = new PropertyValuesHolder(property);
        p.setObjectValues(values);
        p.setEvaluator(evaluator);
        return p;
    }

    public static PropertyValuesHolder ofKeyframe(String propertyName, Keyframe... values) {
        final PropertyValuesHolder p = new PropertyValuesHolder(propertyName);
        p.setKeyframes(values);
        return p;
    }

    public static PropertyValuesHolder ofKeyframe(Property property, Keyframe... values) {
        final PropertyValuesHolder p = new PropertyValuesHolder(property);
        p.setKeyframes(values);
        return p;
    }

    public void setKeyframes(Keyframe... values) {
        mPath = null;
        mKeyframes = values.clone();
        mValueType = values[0].getType();
        mValues = new Object[0];
    }

    /** Its values are those of the path: the points, or the x or y of them. */
    private PropertyValuesHolder along(PathValues path, int part) {
        mPath = path;
        mPart = part;
        mValueType = part == POINT ? PointF.class : part == X || part == Y ? float.class : int.class;
        mValues = new Object[0];
        return this;
    }

    /** One for x and one for y. */
    static PropertyValuesHolder[] alongPath(String x, String y, Path path, boolean whole) {
        return alongPath(new PropertyValuesHolder(x), new PropertyValuesHolder(y), path, whole);
    }

    static PropertyValuesHolder[] alongPath(Property x, Property y, Path path, boolean whole) {
        return alongPath(new PropertyValuesHolder(x), new PropertyValuesHolder(y), path, whole);
    }

    private static PropertyValuesHolder[] alongPath(PropertyValuesHolder x, PropertyValuesHolder y, Path path, boolean whole) {
        final PathValues values = new PathValues(path);
        return new PropertyValuesHolder[] {x.along(values, whole ? WHOLE_X : X), y.along(values, whole ? WHOLE_Y : Y)};
    }

    private Object pathValue(float fraction) {
        if (mPoint == null) mPoint = new PointF();
        mPath.at(fraction, mPoint);
        switch (mPart) {
            case X: return mPoint.x;
            case Y: return mPoint.y;
            case WHOLE_X: return Math.round(mPoint.x);
            case WHOLE_Y: return Math.round(mPoint.y);
            default: return mPoint;
        }
    }

    public static PropertyValuesHolder ofObject(String propertyName, TypeConverter<PointF, ?> converter, Path path) {
        final PropertyValuesHolder p = new PropertyValuesHolder(propertyName).along(new PathValues(path), POINT);
        p.setConverter(converter);
        return p;
    }

    public static <V> PropertyValuesHolder ofObject(Property<?, V> property, TypeConverter<PointF, V> converter, Path path) {
        final PropertyValuesHolder p = new PropertyValuesHolder(property).along(new PathValues(path), POINT);
        p.setConverter(converter);
        return p;
    }

    public static <T, V> PropertyValuesHolder ofObject(Property<?, V> property, TypeConverter<T, V> converter, TypeEvaluator<T> evaluator,
            T... values) {
        final PropertyValuesHolder p = new PropertyValuesHolder(property);
        p.setConverter(converter);
        p.setObjectValues(values);
        p.setEvaluator(evaluator);
        return p;
    }

    public void setConverter(TypeConverter converter) {
        mConverter = converter;
    }

    /** A value of the target as one of the animation's type. */
    @SuppressWarnings("unchecked")
    private Object convertBack(Object value) {
        if (mConverter == null) return value;
        if (!(mConverter instanceof BidirectionalTypeConverter)) {
            throw new IllegalArgumentException("Converter " + mConverter.getClass().getName() + " must be a BidirectionalTypeConverter");
        }
        return ((BidirectionalTypeConverter) mConverter).convertBack(value);
    }

    public void setIntValues(int... values) {
        if (values.length == 1) {
            setKeyframes(Keyframe.ofInt(0), Keyframe.ofInt(1, values[0]));
            return;
        }
        mPath = null;
        mKeyframes = null;
        mValueType = int.class;
        mValues = new Object[values.length];
        for (int i = 0; i < values.length; i++) mValues[i] = values[i];
    }

    public void setFloatValues(float... values) {
        if (values.length == 1) {
            setKeyframes(Keyframe.ofFloat(0), Keyframe.ofFloat(1, values[0]));
            return;
        }
        mPath = null;
        mKeyframes = null;
        mValueType = float.class;
        mValues = new Object[values.length];
        for (int i = 0; i < values.length; i++) mValues[i] = values[i];
    }

    public void setObjectValues(Object... values) {
        if (values.length == 1) {
            setKeyframes(Keyframe.ofObject(0), Keyframe.ofObject(1, values[0]));
            mValueType = mKeyframes[1].getType();
            return;
        }
        mPath = null;
        mKeyframes = null;
        mValueType = values.length > 0 && values[0] != null ? values[0].getClass() : Object.class;
        mValues = values.clone();
    }

    public void setEvaluator(TypeEvaluator evaluator) {
        mEvaluator = evaluator;
    }

    public void setPropertyName(String propertyName) {
        mPropertyName = propertyName;
    }

    public void setProperty(Property property) {
        mProperty = property;
    }

    public String getPropertyName() {
        return mPropertyName;
    }

    @Override
    public PropertyValuesHolder clone() {
        try {
            PropertyValuesHolder newPVH = (PropertyValuesHolder) super.clone();
            newPVH.mValues = mValues.clone();
            newPVH.mPoint = null;
            if (mKeyframes != null) {
                newPVH.mKeyframes = new Keyframe[mKeyframes.length];
                for (int i = 0; i < mKeyframes.length; i++) newPVH.mKeyframes[i] = mKeyframes[i].clone();
            }
            return newPVH;
        } catch (CloneNotSupportedException e) {
            return null;
        }
    }

    void init() {
        if (mEvaluator == null) {
            if (mValueType == int.class) {
                mEvaluator = sIntEvaluator;
            } else if (mValueType == Integer.class) {
                mEvaluator = sIntegerEvaluator;
            } else if (mValueType == float.class || mValueType == Float.class) {
                mEvaluator = sFloatEvaluator;
            }
        }
    }

    private static String getMethodName(String prefix, String propertyName) {
        if (propertyName == null || propertyName.length() == 0) return prefix;
        char firstLetter = Character.toUpperCase(propertyName.charAt(0));
        return prefix + firstLetter + propertyName.substring(1);
    }

    private Method findMethod(Class targetClass, String prefix, Class valueType) {
        String name = getMethodName(prefix, mPropertyName);
        if (valueType == null) return method(targetClass, name);
        Class[] candidates;
        if (valueType == float.class || valueType == Float.class) {
            candidates = new Class[] {float.class, Float.class, double.class, int.class, Double.class, Integer.class};
        } else if (valueType == int.class || valueType == Integer.class) {
            candidates = new Class[] {int.class, Integer.class, float.class, double.class, Float.class, Double.class};
        } else {
            candidates = new Class[] {valueType};
        }
        for (Class c : candidates) {
            final Method m = method(targetClass, name, c);
            if (m == null) continue;
            if (mConverter == null) mValueType = c;
            return m;
        }
        return null;
    }

    /** Null without one. The class may be hidden and, as on Android, so may a setter for a float or an int. */
    private static Method method(Class target, String name, Class... types) {
        Method found = null;
        try {
            found = target.getMethod(name, types);
        } catch (NoSuchMethodException e) {
            final boolean number = types.length == 1 && (types[0] == float.class || types[0] == int.class);
            for (Class c = target; number && found == null && c != null; c = c.getSuperclass()) {
                try {
                    for (Method m : c.getDeclaredMethods()) {
                        if (m.getName().equals(name) && m.getReturnType() == void.class && java.util.Arrays.equals(m.getParameterTypes(), types)) found = m;
                    }
                } catch (LinkageError missing) {
                    // Another of its hidden methods names a class that the app does not contain: only public setters count.
                }
            }
        }
        if (found != null) found.trySetAccessible();
        return found;
    }

    void setupSetterAndGetter(Object target) {
        if (mProperty != null) {
            try {
                for (int i = 0; i < mValues.length; i++) {
                    if (mValues[i] == null) mValues[i] = convertBack(mProperty.get(target));
                }
                if (asksTarget()) fillKeyframes(mProperty.get(target));
                return;
            } catch (ClassCastException e) {
                mProperty = null;
            }
        }
        Class targetClass = target.getClass();
        if (mSetter == null) {
            final Class type = mConverter != null ? mConverter.getTargetType() : mValueType;
            mSetter = findMethod(targetClass, "set", type);
            if (mSetter == null) {
                android.util.Log.w("PropertyValuesHolder", "Method " + getMethodName("set", mPropertyName)
                        + "() with type " + type + " not found on target class " + targetClass);
            }
        }
        for (int i = 0; i < mValues.length; i++) {
            if (mValues[i] == null) {
                if (mGetter == null) mGetter = findMethod(targetClass, "get", null);
                if (mGetter != null) {
                    try {
                        mValues[i] = convertBack(mGetter.invoke(target));
                    } catch (InvocationTargetException | IllegalAccessException e) {
                        android.util.Log.e("PropertyValuesHolder", e.toString());
                    }
                }
            }
        }
        if (asksTarget()) {
            if (mGetter == null) mGetter = findMethod(targetClass, "get", null);
            if (mGetter != null) {
                try {
                    fillKeyframes(mGetter.invoke(target));
                } catch (InvocationTargetException | IllegalAccessException e) {
                    android.util.Log.e("PropertyValuesHolder", e.toString());
                }
            }
        }
    }

    private boolean asksTarget() {
        if (mKeyframes != null) {
            for (Keyframe k : mKeyframes) if (!k.hasValue() || k.mFromTarget) return true;
        }
        return false;
    }

    private void fillKeyframes(Object value) {
        value = convertBack(value);
        for (Keyframe k : mKeyframes) {
            if (k.hasValue() && !k.mFromTarget) continue;
            k.setValue(value);
            k.mFromTarget = true;
        }
    }


    void setAnimatedValue(Object target) {
        if (mProperty != null) {
            mProperty.set(target, getAnimatedValue());
            return;
        }
        if (mSetter != null) {
            try {
                Object v = getAnimatedValue();
                if (mConverter != null) {
                    // The converter has made it what the setter takes.
                } else if (mValueType == int.class || mValueType == Integer.class) {
                    v = ((Number) v).intValue();
                } else if (mValueType == float.class || mValueType == Float.class) {
                    v = ((Number) v).floatValue();
                } else if (mValueType == double.class || mValueType == Double.class) {
                    v = ((Number) v).doubleValue();
                }
                mSetter.invoke(target, v);
            } catch (InvocationTargetException | IllegalAccessException e) {
                android.util.Log.e("PropertyValuesHolder", e.toString());
            }
        }
    }

    @SuppressWarnings("unchecked")
    void calculateValue(float fraction) {
        final Object value = mPath != null ? pathValue(fraction) : mKeyframes != null ? between(fraction) : evaluate(fraction);
        mAnimatedValue = mConverter != null ? mConverter.convert(value) : value;

    }

    /** The value between the two keyframes around this time. Before 0 and after 1 it goes on as next to them. */
    @SuppressWarnings("unchecked")
    private Object between(float fraction) {
        final int last = mKeyframes.length - 1;
        if (last == 0) return mKeyframes[0].getValue();
        // From one object to another it takes the whole time, whatever the keyframes say.
        final Class type = mKeyframes[0].getType();
        final boolean whole = last == 1 && !(type.isPrimitive() && type == mKeyframes[1].getType());
        final boolean inside = !whole && fraction > 0 && fraction < 1;
        int next = fraction >= 1 ? last : 1;
        if (inside) {
            while (next <= last && fraction >= mKeyframes[next].getFraction()) next++;
            if (next > last) return mKeyframes[last].getValue();
        }
        final Keyframe from = mKeyframes[next - 1], to = mKeyframes[next];
        final TimeInterpolator pace = to.getInterpolator();
        if (pace != null && !inside) fraction = pace.getInterpolation(fraction);
        final float start = whole ? 0 : from.getFraction(), length = whole ? 1 : to.getFraction() - start;
        float t = length != 0 ? (fraction - start) / length : 1;
        if (pace != null && inside) t = pace.getInterpolation(t);
        return mEvaluator.evaluate(t, from.getValue(), to.getValue());
    }

    @SuppressWarnings("unchecked")
    private Object evaluate(float fraction) {
        final int n = mValues.length;
        if (fraction <= 0f) return mEvaluator.evaluate(fraction * (n - 1), mValues[0], mValues[1]);
        if (fraction >= 1f) {
            float f = (fraction - (n - 2) / (float) (n - 1)) * (n - 1);
            return mEvaluator.evaluate(f, mValues[n - 2], mValues[n - 1]);
        }
        float scaled = fraction * (n - 1);
        int index = Math.min((int) scaled, n - 2);
        return mEvaluator.evaluate(scaled - index, mValues[index], mValues[index + 1]);
    }

    Object getAnimatedValue() {
        return mAnimatedValue;
    }

    @Override
    public String toString() {
        if (mKeyframes != null) {
            final StringBuilder text = new StringBuilder(mPropertyName).append(':');
            for (Keyframe k : mKeyframes) text.append(' ').append(k.getValue()).append(" at ").append(k.getFraction());
            return text.toString();
        }
        return mPropertyName + ": " + (mPath != null ? "along a path" : java.util.Arrays.toString(mValues));

    }
}
