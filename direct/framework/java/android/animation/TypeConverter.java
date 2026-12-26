package android.animation;

/** Makes the values of an animation into the type of a property. */
public abstract class TypeConverter<T, V> {
    private final Class<T> mFromClass;
    private final Class<V> mToClass;

    public TypeConverter(Class<T> fromClass, Class<V> toClass) {
        mFromClass = fromClass;
        mToClass = toClass;
    }

    Class<T> getSourceType() {
        return mFromClass;
    }

    Class<V> getTargetType() {
        return mToClass;
    }

    public abstract V convert(T value);
}
