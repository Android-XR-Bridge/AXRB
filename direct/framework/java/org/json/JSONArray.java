package org.json;

import java.lang.reflect.Array;
import java.util.ArrayList;
import java.util.Collection;
import java.util.List;

/** A dense indexed sequence of values. */
public class JSONArray {
    private final List<Object> mValues = new ArrayList<>();

    public JSONArray() {}

    public JSONArray(Collection copyFrom) {
        if (copyFrom != null) for (Object o : copyFrom) mValues.add(JSONObject.wrap(o));
    }

    public JSONArray(JSONTokener readFrom) throws JSONException {
        final Object o = readFrom.nextValue();
        if (!(o instanceof JSONArray)) throw Values.wrongType(o, "JSONArray");
        mValues.addAll(((JSONArray) o).mValues);
    }

    public JSONArray(String json) throws JSONException {
        this(new JSONTokener(json));
    }

    public JSONArray(Object array) throws JSONException {
        if (!array.getClass().isArray()) throw new JSONException("Not a primitive array: " + array.getClass());
        final int n = Array.getLength(array);
        for (int i = 0; i < n; i++) put(JSONObject.wrap(Array.get(array, i)));
    }

    public int length() {
        return mValues.size();
    }

    public JSONArray put(boolean value) {
        mValues.add(value);
        return this;
    }

    public JSONArray put(double value) throws JSONException {
        mValues.add(Values.checkFinite(value));
        return this;
    }

    public JSONArray put(int value) {
        mValues.add(value);
        return this;
    }

    public JSONArray put(long value) {
        mValues.add(value);
        return this;
    }

    public JSONArray put(Object value) {
        mValues.add(value);
        return this;
    }

    public JSONArray put(int index, boolean value) throws JSONException {
        return put(index, (Object) value);
    }

    public JSONArray put(int index, double value) throws JSONException {
        return put(index, (Object) value);
    }

    public JSONArray put(int index, int value) throws JSONException {
        return put(index, (Object) value);
    }

    public JSONArray put(int index, long value) throws JSONException {
        return put(index, (Object) value);
    }

    public JSONArray put(int index, Object value) throws JSONException {
        if (value instanceof Number) Values.checkFinite(((Number) value).doubleValue());
        while (mValues.size() <= index) mValues.add(null);
        mValues.set(index, value);
        return this;
    }

    public boolean isNull(int index) {
        final Object v = opt(index);
        return v == null || v == JSONObject.NULL;
    }

    public Object get(int index) throws JSONException {
        if (index < 0 || index >= mValues.size()) throw new JSONException("Index " + index + " out of range [0.." + mValues.size() + ")");
        final Object v = mValues.get(index);
        if (v == null) throw new JSONException("Value at " + index + " is null.");
        return v;
    }

    public Object opt(int index) {
        return index < 0 || index >= mValues.size() ? null : mValues.get(index);
    }

    public Object remove(int index) {
        return index < 0 || index >= mValues.size() ? null : mValues.remove(index);
    }

    public boolean getBoolean(int index) throws JSONException {
        final Object v = get(index);
        final Boolean r = Values.toBoolean(v);
        if (r == null) throw Values.wrongType(index, v, "boolean");
        return r;
    }

    public boolean optBoolean(int index) {
        return optBoolean(index, false);
    }

    public boolean optBoolean(int index, boolean fallback) {
        final Boolean r = Values.toBoolean(opt(index));
        return r != null ? r : fallback;
    }

    public double getDouble(int index) throws JSONException {
        final Object v = get(index);
        final Double r = Values.toDouble(v);
        if (r == null) throw Values.wrongType(index, v, "double");
        return r;
    }

    public double optDouble(int index) {
        return optDouble(index, Double.NaN);
    }

    public double optDouble(int index, double fallback) {
        final Double r = Values.toDouble(opt(index));
        return r != null ? r : fallback;
    }

    public int getInt(int index) throws JSONException {
        final Object v = get(index);
        final Integer r = Values.toInteger(v);
        if (r == null) throw Values.wrongType(index, v, "int");
        return r;
    }

    public int optInt(int index) {
        return optInt(index, 0);
    }

    public int optInt(int index, int fallback) {
        final Integer r = Values.toInteger(opt(index));
        return r != null ? r : fallback;
    }

    public long getLong(int index) throws JSONException {
        final Object v = get(index);
        final Long r = Values.toLong(v);
        if (r == null) throw Values.wrongType(index, v, "long");
        return r;
    }

    public long optLong(int index) {
        return optLong(index, 0L);
    }

    public long optLong(int index, long fallback) {
        final Long r = Values.toLong(opt(index));
        return r != null ? r : fallback;
    }

    public String getString(int index) throws JSONException {
        return Values.toString(get(index));
    }

    public String optString(int index) {
        return optString(index, "");
    }

    public String optString(int index, String fallback) {
        final String r = Values.toString(opt(index));
        return r != null ? r : fallback;
    }

    public JSONArray getJSONArray(int index) throws JSONException {
        final Object v = get(index);
        if (v instanceof JSONArray) return (JSONArray) v;
        throw Values.wrongType(index, v, "JSONArray");
    }

    public JSONArray optJSONArray(int index) {
        final Object v = opt(index);
        return v instanceof JSONArray ? (JSONArray) v : null;
    }

    public JSONObject getJSONObject(int index) throws JSONException {
        final Object v = get(index);
        if (v instanceof JSONObject) return (JSONObject) v;
        throw Values.wrongType(index, v, "JSONObject");
    }

    public JSONObject optJSONObject(int index) {
        final Object v = opt(index);
        return v instanceof JSONObject ? (JSONObject) v : null;
    }

    public JSONObject toJSONObject(JSONArray names) throws JSONException {
        final int n = names == null ? 0 : Math.min(names.length(), mValues.size());
        if (n == 0) return null;
        final JSONObject out = new JSONObject();
        for (int i = 0; i < n; i++) out.put(Values.toString(names.opt(i)), opt(i));
        return out;
    }

    public String join(String separator) throws JSONException {
        final StringBuilder out = new StringBuilder();
        for (int i = 0; i < mValues.size(); i++) {
            if (i > 0) out.append(separator);
            out.append(JSONStringer.text(mValues.get(i)));
        }
        return out.toString();
    }

    @Override
    public String toString() {
        try {
            final JSONStringer out = new JSONStringer();
            writeTo(out);
            return out.toString();
        } catch (JSONException e) {
            return null;
        }
    }

    public String toString(int indentSpaces) throws JSONException {
        final JSONStringer out = new JSONStringer(indentSpaces);
        writeTo(out);
        return out.toString();
    }

    void writeTo(JSONStringer out) throws JSONException {
        out.array();
        for (Object v : mValues) out.value(v);
        out.endArray();
    }

    @Override
    public boolean equals(Object o) {
        return o instanceof JSONArray && ((JSONArray) o).mValues.equals(mValues);
    }

    @Override
    public int hashCode() {
        return mValues.hashCode();
    }
}
