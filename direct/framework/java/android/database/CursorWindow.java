package android.database;

import android.database.sqlite.SQLiteClosable;
import android.os.Parcel;
import android.os.Parcelable;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;

/** Rows of a cursor: each value a Long, Double, String, byte[] or null. */
public class CursorWindow extends SQLiteClosable implements Parcelable {
    private final String mName;
    private final ArrayList<Object[]> mRows = new ArrayList<>();
    private int mStart;
    private int mColumns;

    public CursorWindow(String name) {
        mName = name != null && !name.isEmpty() ? name : "<unnamed>";
    }

    public CursorWindow(String name, long windowSizeBytes) {
        this(name);
    }

    @Deprecated
    public CursorWindow(boolean localWindow) {
        this((String) null);
    }

    public void clear() {
        mStart = 0;
        mColumns = 0;
        mRows.clear();
    }

    @Override
    protected void onAllReferencesReleased() {
        mRows.clear();
    }

    public int getStartPosition() {
        return mStart;
    }

    public void setStartPosition(int position) {
        mStart = position;
    }

    public int getNumRows() {
        return mRows.size();
    }

    public boolean setNumColumns(int columns) {
        if (!mRows.isEmpty() && columns != mColumns) return false;
        mColumns = columns;
        return true;
    }

    public boolean allocRow() {
        return mRows.add(new Object[mColumns]);
    }

    public void freeLastRow() {
        if (!mRows.isEmpty()) mRows.remove(mRows.size() - 1);
    }

    private boolean put(Object value, int row, int column) {
        final int index = row - mStart;
        if (index < 0 || index >= mRows.size() || column < 0 || column >= mColumns) return false;
        mRows.get(index)[column] = value;
        return true;
    }

    public boolean putBlob(byte[] value, int row, int column) {
        return put(value, row, column);
    }

    public boolean putString(String value, int row, int column) {
        return put(value, row, column);
    }

    public boolean putLong(long value, int row, int column) {
        return put(value, row, column);
    }

    public boolean putDouble(double value, int row, int column) {
        return put(value, row, column);
    }

    public boolean putNull(int row, int column) {
        return put(null, row, column);
    }

    private Object get(int row, int column) {
        final int index = row - mStart;
        if (index < 0 || index >= mRows.size() || column < 0 || column >= mColumns) {
            throw new IllegalStateException("Couldn't read row " + index + ", col " + column
                    + " from CursorWindow.  Make sure the Cursor is initialized correctly before accessing data from it.");
        }
        return mRows.get(index)[column];
    }

    public int getType(int row, int column) {
        final Object value = get(row, column);
        if (value instanceof String) return Cursor.FIELD_TYPE_STRING;
        if (value instanceof Long) return Cursor.FIELD_TYPE_INTEGER;
        if (value instanceof Double) return Cursor.FIELD_TYPE_FLOAT;
        return value == null ? Cursor.FIELD_TYPE_NULL : Cursor.FIELD_TYPE_BLOB;
    }

    @Deprecated
    public boolean isNull(int row, int column) {
        return getType(row, column) == Cursor.FIELD_TYPE_NULL;
    }

    @Deprecated
    public boolean isBlob(int row, int column) {
        final int type = getType(row, column);
        return type == Cursor.FIELD_TYPE_BLOB || type == Cursor.FIELD_TYPE_NULL;
    }

    @Deprecated
    public boolean isLong(int row, int column) {
        return getType(row, column) == Cursor.FIELD_TYPE_INTEGER;
    }

    @Deprecated
    public boolean isFloat(int row, int column) {
        return getType(row, column) == Cursor.FIELD_TYPE_FLOAT;
    }

    @Deprecated
    public boolean isString(int row, int column) {
        final int type = getType(row, column);
        return type == Cursor.FIELD_TYPE_STRING || type == Cursor.FIELD_TYPE_NULL;
    }

    /** Android hands out the characters of a String with their terminating zero. */
    public byte[] getBlob(int row, int column) {
        final Object value = get(row, column);
        if (value == null) return null;
        if (value instanceof byte[]) return ((byte[]) value).clone();
        if (value instanceof String) return (value + "\0").getBytes(StandardCharsets.UTF_8);
        throw new android.database.sqlite.SQLiteException(
                (value instanceof Long ? "INTEGER" : "FLOAT") + " data in nativeGetBlob ");
    }

    public String getString(int row, int column) {
        final Object value = get(row, column);
        if (value == null) return null;
        if (value instanceof byte[]) throw new android.database.sqlite.SQLiteException("Unable to convert BLOB to string");
        return value instanceof Double ? number((Double) value) : value.toString();
    }

    /** As printf's %g with 15 digits writes it, which is how SQLite turns a number into text. */
    private static String number(double value) {
        if (Double.isNaN(value)) return "nan";
        if (Double.isInfinite(value)) return value > 0 ? "inf" : "-inf";
        if (value == 0) return "0";
        final java.math.BigDecimal rounded = new java.math.BigDecimal(value).round(new java.math.MathContext(15)).stripTrailingZeros();
        final int exponent = rounded.precision() - rounded.scale() - 1;
        if (exponent >= -4 && exponent < 15) return rounded.toPlainString();
        String digits = rounded.unscaledValue().abs().toString();
        if (digits.length() > 1) digits = digits.charAt(0) + "." + digits.substring(1);
        return (value < 0 ? "-" : "") + digits + (exponent < 0 ? "e-" : "e+") + (Math.abs(exponent) < 10 ? "0" : "") + Math.abs(exponent);
    }

    public void copyStringToBuffer(int row, int column, CharArrayBuffer buffer) {
        if (buffer == null) throw new IllegalArgumentException("CharArrayBuffer should not be null");
        final String text = getString(row, column);
        final int length = text == null ? 0 : text.length();
        if (buffer.data == null || buffer.data.length < length) buffer.data = new char[length];
        if (length > 0) text.getChars(0, length, buffer.data, 0);
        buffer.sizeCopied = length;
    }

    public long getLong(int row, int column) {
        final Object value = get(row, column);
        if (value instanceof Number) return ((Number) value).longValue();
        if (value instanceof String) return leadingLong((String) value);
        if (value == null) return 0;
        throw new android.database.sqlite.SQLiteException("Unable to convert BLOB to long");
    }

    public double getDouble(int row, int column) {
        final Object value = get(row, column);
        if (value instanceof Number) return ((Number) value).doubleValue();
        if (value instanceof String) return leadingDouble((String) value);
        if (value == null) return 0;
        throw new android.database.sqlite.SQLiteException("Unable to convert BLOB to double");
    }

    /** The number a text starts with, 0 without one. */
    private static long leadingLong(String text) {
        final String s = text.trim();
        int end = !s.isEmpty() && (s.charAt(0) == '-' || s.charAt(0) == '+') ? 1 : 0;
        final int digits = end;
        while (end < s.length() && s.charAt(end) >= '0' && s.charAt(end) <= '9') end++;
        if (end == digits) return 0;
        final java.math.BigInteger value = new java.math.BigInteger(s.substring(0, end));
        if (value.bitLength() < 64) return value.longValue();
        return value.signum() < 0 ? Long.MIN_VALUE : Long.MAX_VALUE;
    }

    private static final java.util.regex.Pattern DECIMAL =
            java.util.regex.Pattern.compile("[+-]?(\\d+\\.?\\d*|\\.\\d+)([eE][+-]?\\d+)?");

    private static double leadingDouble(String text) {
        final java.util.regex.Matcher m = DECIMAL.matcher(text.trim());
        return m.lookingAt() ? Double.parseDouble(m.group()) : 0;
    }

    public short getShort(int row, int column) {
        return (short) getLong(row, column);
    }

    public int getInt(int row, int column) {
        return (int) getLong(row, column);
    }

    public float getFloat(int row, int column) {
        return (float) getDouble(row, column);
    }

    public static final Parcelable.Creator<CursorWindow> CREATOR = new Parcelable.Creator<CursorWindow>() {
        public CursorWindow createFromParcel(Parcel source) {
            final CursorWindow window = new CursorWindow(source.readString());
            window.mStart = source.readInt();
            window.mColumns = source.readInt();
            for (int rows = source.readInt(); rows > 0; rows--) {
                final Object[] row = new Object[window.mColumns];
                for (int i = 0; i < row.length; i++) row[i] = source.readValue(null);
                window.mRows.add(row);
            }
            return window;
        }

        public CursorWindow[] newArray(int size) {
            return new CursorWindow[size];
        }
    };

    public static CursorWindow newFromParcel(Parcel p) {
        return CREATOR.createFromParcel(p);
    }

    @Override
    public int describeContents() {
        return 0;
    }

    @Override
    public void writeToParcel(Parcel dest, int flags) {
        dest.writeString(mName);
        dest.writeInt(mStart);
        dest.writeInt(mColumns);
        dest.writeInt(mRows.size());
        for (Object[] row : mRows) {
            for (Object value : row) dest.writeValue(value);
        }
        if ((flags & PARCELABLE_WRITE_RETURN_VALUE) != 0) releaseReference();
    }

    @Override
    public String toString() {
        return mName + " {" + Integer.toHexString(System.identityHashCode(this)) + "}";
    }
}
