package android.util;

import java.util.Arrays;

public class SparseLongArray implements Cloneable {
    private int[] mKeys;
    private long[] mValues;
    private int mSize;

    public SparseLongArray() {
        this(10);
    }

    public SparseLongArray(int initialCapacity) {
        if (initialCapacity < 1) initialCapacity = 1;
        mKeys = new int[initialCapacity];
        mValues = new long[initialCapacity];
    }

    @Override
    public SparseLongArray clone() {
        SparseLongArray clone = new SparseLongArray(Math.max(1, mKeys.length));
        clone.mKeys = mKeys.clone();
        clone.mValues = mValues.clone();
        clone.mSize = mSize;
        return clone;
    }

    public long get(int key) {
        return get(key, 0);
    }

    public long get(int key, long valueIfKeyNotFound) {
        int i = SparseArray.binarySearch(mKeys, mSize, key);
        return i < 0 ? valueIfKeyNotFound : mValues[i];
    }

    public void delete(int key) {
        int i = SparseArray.binarySearch(mKeys, mSize, key);
        if (i >= 0) removeAt(i);
    }

    public void removeAt(int index) {
        System.arraycopy(mKeys, index + 1, mKeys, index, mSize - (index + 1));
        System.arraycopy(mValues, index + 1, mValues, index, mSize - (index + 1));
        mSize--;
    }

    public void put(int key, long value) {
        int i = SparseArray.binarySearch(mKeys, mSize, key);
        if (i >= 0) {
            mValues[i] = value;
            return;
        }
        i = ~i;
        if (mSize >= mKeys.length) {
            int n = Math.max(mSize * 2, 4);
            mKeys = Arrays.copyOf(mKeys, n);
            mValues = Arrays.copyOf(mValues, n);
        }
        System.arraycopy(mKeys, i, mKeys, i + 1, mSize - i);
        System.arraycopy(mValues, i, mValues, i + 1, mSize - i);
        mKeys[i] = key;
        mValues[i] = value;
        mSize++;
    }

    public int size() {
        return mSize;
    }

    public int keyAt(int index) {
        if (index >= mSize) throw new ArrayIndexOutOfBoundsException(index);
        return mKeys[index];
    }

    public long valueAt(int index) {
        if (index >= mSize) throw new ArrayIndexOutOfBoundsException(index);
        return mValues[index];
    }

    public int indexOfKey(int key) {
        return SparseArray.binarySearch(mKeys, mSize, key);
    }

    public int indexOfValue(long value) {
        for (int i = 0; i < mSize; i++) if (mValues[i] == value) return i;
        return -1;
    }

    public void clear() {
        mSize = 0;
    }

    public void append(int key, long value) {
        put(key, value);
    }

    @Override
    public String toString() {
        if (mSize <= 0) return "{}";
        StringBuilder b = new StringBuilder("{");
        for (int i = 0; i < mSize; i++) {
            if (i > 0) b.append(", ");
            b.append(mKeys[i]).append('=').append(mValues[i]);
        }
        return b.append('}').toString();
    }
}
