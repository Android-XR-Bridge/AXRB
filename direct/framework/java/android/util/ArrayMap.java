package android.util;

import java.util.AbstractCollection;
import java.util.AbstractMap;
import java.util.AbstractSet;
import java.util.Arrays;
import java.util.Collection;
import java.util.ConcurrentModificationException;
import java.util.Iterator;
import java.util.Map;
import java.util.NoSuchElementException;
import java.util.Objects;
import java.util.Set;
import java.util.function.BiConsumer;

/**
 * A map in arrays, for few entries. They are in the order of their keys' hash
 * codes (null counts as 0), those with the same one in the order they came:
 * apps go over them by index.
 */
@SuppressWarnings("unchecked")
public final class ArrayMap<K, V> extends AbstractMap<K, V> {
    private static final int[] NO_HASHES = {};
    private static final Object[] NOTHING = {};
    private int[] hashes = NO_HASHES;
    private Object[] keys = NOTHING;
    private Object[] values = NOTHING;
    private int size;

    public ArrayMap() {}

    public ArrayMap(int capacity) {
        ensureCapacity(capacity);
    }

    public ArrayMap(ArrayMap<K, V> map) {
        if (map != null) putAll(map);
    }

    private void resize(int capacity) {
        hashes = Arrays.copyOf(hashes, capacity);
        keys = Arrays.copyOf(keys, capacity);
        values = Arrays.copyOf(values, capacity);
    }

    public void ensureCapacity(int minimumCapacity) {
        if (hashes.length < minimumCapacity) resize(minimumCapacity);
    }

    private static int hash(Object key) {
        return key == null ? 0 : key.hashCode();
    }

    /** The key's index, or ~i if it is not there and belongs at i. */
    private int find(Object key, int hash) {
        int i;
        try {
            i = Arrays.binarySearch(hashes, 0, size, hash);
        } catch (ArrayIndexOutOfBoundsException e) {  // another thread is changing the map
            throw new ConcurrentModificationException();
        }
        if (i < 0) return i;
        while (i > 0 && hashes[i - 1] == hash) i--;
        for (; i < size && hashes[i] == hash; i++) if (Objects.equals(key, keys[i])) return i;
        return ~i;
    }

    public int indexOfKey(Object key) {
        return find(key, hash(key));
    }

    public int indexOfValue(Object value) {
        for (int i = 0; i < size; i++) if (Objects.equals(value, values[i])) return i;
        return -1;
    }

    /** An index behind the last entry may still be inside of the arrays. */
    private void check(int index) {
        if (index >= size) throw new ArrayIndexOutOfBoundsException(index);
    }

    public K keyAt(int index) {
        check(index);
        return (K) keys[index];
    }

    public V valueAt(int index) {
        check(index);
        return (V) values[index];
    }

    public V setValueAt(int index, V value) {
        check(index);
        final V old = (V) values[index];
        values[index] = value;
        return old;
    }

    public V removeAt(int index) {
        check(index);
        final V old = (V) values[index];
        if (size == 1) {
            clear();
            return old;
        }
        if (hashes.length > 8 && size < hashes.length / 3) resize(size > 8 ? size + (size >> 1) : 8);  // not a large map any more
        size--;
        System.arraycopy(hashes, index + 1, hashes, index, size - index);
        System.arraycopy(keys, index + 1, keys, index, size - index);
        System.arraycopy(values, index + 1, values, index, size - index);
        keys[size] = values[size] = null;
        return old;
    }

    @Override
    public int size() {
        return size;
    }

    @Override
    public void clear() {
        hashes = NO_HASHES;
        keys = values = NOTHING;
        size = 0;
    }

    @Override
    public boolean containsKey(Object key) {
        return indexOfKey(key) >= 0;
    }

    @Override
    public boolean containsValue(Object value) {
        return indexOfValue(value) >= 0;
    }

    @Override
    public V get(Object key) {
        final int index = indexOfKey(key);
        return index >= 0 ? (V) values[index] : null;
    }

    @Override
    public V put(K key, V value) {
        final int before = size;
        final int hash = hash(key);
        int index = find(key, hash);
        if (index >= 0) return setValueAt(index, value);
        index = ~index;
        if (size == hashes.length) resize(size < 4 ? 4 : size < 8 ? 8 : size + (size >> 1));
        if (size != before) throw new ConcurrentModificationException();  // by a key's equals()
        System.arraycopy(hashes, index, hashes, index + 1, size - index);
        System.arraycopy(keys, index, keys, index + 1, size - index);
        System.arraycopy(values, index, values, index + 1, size - index);
        hashes[index] = hash;
        keys[index] = key;
        values[index] = value;
        size++;
        return null;
    }

    @Override
    public void putAll(Map<? extends K, ? extends V> map) {
        ensureCapacity(size + map.size());
        super.putAll(map);
    }

    public void putAll(ArrayMap<? extends K, ? extends V> map) {
        putAll((Map<? extends K, ? extends V>) map);
    }

    @Override
    public V remove(Object key) {
        final int index = indexOfKey(key);
        return index >= 0 ? removeAt(index) : null;
    }

    @Override
    public void forEach(BiConsumer<? super K, ? super V> action) {
        Objects.requireNonNull(action);
        final int count = size;
        for (int i = 0; i < count; i++) {
            if (size != count) throw new ConcurrentModificationException();
            action.accept((K) keys[i], (V) values[i]);
        }
    }

    /** Whether all of these are keys of the map. */
    public boolean containsAll(Collection<?> collection) {
        return keySet().containsAll(collection);
    }

    public boolean removeAll(Collection<?> collection) {
        return keySet().removeAll(collection);
    }

    public boolean retainAll(Collection<?> collection) {
        return keySet().retainAll(collection);
    }

    /** Goes over as many entries as there are now. Removing others meanwhile makes it skip some, as on Android. */
    private abstract class Entries<T> implements Iterator<T> {
        private int next;
        private int end = size;
        private boolean removable;

        abstract T at(int index);

        @Override
        public boolean hasNext() {
            return next < end;
        }

        @Override
        public T next() {
            if (next >= end) throw new NoSuchElementException();
            final T item = at(next);
            next++;
            removable = true;
            return item;
        }

        @Override
        public void remove() {
            if (!removable) throw new IllegalStateException();
            removable = false;
            end--;
            removeAt(--next);
        }
    }

    /** May be kept. Android's is the iterator itself, and shows the next entry after next(). */
    private final class Entry implements Map.Entry<K, V> {
        private final K key;
        private V value;
        private int index;

        Entry(int index) {
            this.index = index;
            key = (K) keys[index];
            value = (V) values[index];
        }

        private boolean present() {
            if (index < 0 || index >= size || keys[index] != key) index = indexOfKey(key);
            return index >= 0;
        }

        @Override
        public K getKey() {
            return key;
        }

        @Override
        public V getValue() {
            if (present()) value = (V) values[index];
            return value;
        }

        @Override
        public V setValue(V to) {
            if (!present()) throw new IllegalStateException("the entry is not in the map any more");
            return setValueAt(index, to);
        }

        @Override
        public boolean equals(Object o) {
            return o instanceof Map.Entry<?, ?> e && Objects.equals(key, e.getKey()) && Objects.equals(getValue(), e.getValue());
        }

        @Override
        public int hashCode() {
            return hash(key) ^ hash(getValue());
        }

        @Override
        public String toString() {
            return key + "=" + getValue();
        }
    }

    @Override
    public Set<K> keySet() {
        return new AbstractSet<K>() {
            @Override
            public Iterator<K> iterator() {
                return new Entries<K>() {
                    @Override
                    K at(int index) {
                        return (K) keys[index];
                    }
                };
            }

            @Override
            public int size() {
                return size;
            }

            @Override
            public boolean contains(Object key) {
                return containsKey(key);
            }

            @Override
            public boolean remove(Object key) {
                final int index = indexOfKey(key);
                if (index >= 0) removeAt(index);
                return index >= 0;
            }

            @Override
            public void clear() {
                ArrayMap.this.clear();
            }
        };
    }

    @Override
    public Collection<V> values() {
        return new AbstractCollection<V>() {
            @Override
            public Iterator<V> iterator() {
                return new Entries<V>() {
                    @Override
                    V at(int index) {
                        return (V) values[index];
                    }
                };
            }

            @Override
            public int size() {
                return size;
            }

            @Override
            public void clear() {
                ArrayMap.this.clear();
            }
        };
    }

    @Override
    public Set<Map.Entry<K, V>> entrySet() {
        return new AbstractSet<Map.Entry<K, V>>() {
            @Override
            public Iterator<Map.Entry<K, V>> iterator() {
                return new Entries<Map.Entry<K, V>>() {
                    @Override
                    Map.Entry<K, V> at(int index) {
                        return new Entry(index);
                    }
                };
            }

            @Override
            public int size() {
                return size;
            }

            @Override
            public boolean contains(Object o) {
                if (!(o instanceof Map.Entry<?, ?> e)) return false;
                final int index = indexOfKey(e.getKey());
                return index >= 0 && Objects.equals(values[index], e.getValue());
            }

            @Override
            public boolean addAll(Collection<? extends Map.Entry<K, V>> entries) {
                final int before = size;
                for (Map.Entry<K, V> e : entries) put(e.getKey(), e.getValue());
                return size != before;
            }

            @Override
            public void clear() {
                ArrayMap.this.clear();
            }
        };
    }
}
