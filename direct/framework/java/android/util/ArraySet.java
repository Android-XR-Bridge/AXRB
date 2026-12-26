package android.util;

import java.util.AbstractSet;
import java.util.Collection;
import java.util.Iterator;
import java.util.StringJoiner;

/** A set in arrays, for few elements, in the order of an ArrayMap's keys. */
public final class ArraySet<E> extends AbstractSet<E> {
    private final ArrayMap<E, Object> map;

    public ArraySet() {
        this(0);
    }

    public ArraySet(int capacity) {
        map = new ArrayMap<>(capacity);
    }

    public ArraySet(ArraySet<E> set) {
        this((Collection<E>) set);
    }

    public ArraySet(Collection<? extends E> set) {
        this(0);
        if (set != null) addAll(set);
    }

    public ArraySet(E[] array) {
        this(0);
        if (array != null) for (E value : array) add(value);
    }

    public void ensureCapacity(int minimumCapacity) {
        map.ensureCapacity(minimumCapacity);
    }

    public int indexOf(Object key) {
        return map.indexOfKey(key);
    }

    public E valueAt(int index) {
        return map.keyAt(index);
    }

    public E removeAt(int index) {
        final E old = map.keyAt(index);
        map.removeAt(index);
        return old;
    }

    @Override
    public int size() {
        return map.size();
    }

    @Override
    public void clear() {
        map.clear();
    }

    @Override
    public boolean contains(Object key) {
        return map.containsKey(key);
    }

    @Override
    public boolean add(E value) {
        final int before = map.size();
        map.put(value, null);
        return map.size() != before;
    }

    @Override
    public boolean addAll(Collection<? extends E> collection) {
        map.ensureCapacity(map.size() + collection.size());
        return super.addAll(collection);
    }

    public void addAll(ArraySet<? extends E> set) {
        addAll((Collection<? extends E>) set);
    }

    @Override
    public boolean remove(Object object) {
        return map.keySet().remove(object);
    }

    public boolean removeAll(ArraySet<? extends E> set) {
        return removeAll((Collection<? extends E>) set);
    }

    @Override
    public Iterator<E> iterator() {
        return map.keySet().iterator();
    }

    /** In braces, unlike other sets. */
    @Override
    public String toString() {
        final StringJoiner list = new StringJoiner(", ", "{", "}");
        for (E value : this) list.add(value == this ? "(this Set)" : String.valueOf(value));
        return list.toString();
    }
}
