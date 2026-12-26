package android.animation;

/** A TypeConverter for both directions: an animation can start at the property's value of the moment. */
public abstract class BidirectionalTypeConverter<T, V> extends TypeConverter<T, V> {
    private BidirectionalTypeConverter<V, T> mInverse;

    public BidirectionalTypeConverter(Class<T> fromClass, Class<V> toClass) {
        super(fromClass, toClass);
    }

    public abstract T convertBack(V value);

    public BidirectionalTypeConverter<V, T> invert() {
        if (mInverse == null) {
            final BidirectionalTypeConverter<T, V> forward = this;
            mInverse = new BidirectionalTypeConverter<V, T>(getTargetType(), getSourceType()) {
                @Override
                public T convert(V value) {
                    return forward.convertBack(value);
                }

                @Override
                public V convertBack(T value) {
                    return forward.convert(value);
                }
            };
        }
        return mInverse;
    }
}
