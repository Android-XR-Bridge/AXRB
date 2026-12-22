package org.json;

import java.util.Collection;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Set;

/** A modifiable set of name/value mappings, in the order they were added. */
public class JSONObject {
    public static final Object NULL = new Object() {
        @Override
        public boolean equals(Object o) {
            return o == this || o == null;
        }

        @Override
        public int hashCode() {
            return 0;
        }

        @Override
        public String toString() {
            return "null";
        }
    };

    private final LinkedHashMap<String, Object> mValues = new LinkedHashMap<>();

    public JSONObject() {}

    public JSONObject(Map copyFrom) {
        for (Object o : copyFrom.entrySet()) {
            final Map.Entry<?, ?> e = (Map.Entry<?, ?>) o;
            if (e.getKey() == null) throw new NullPointerException("key == null");
            mValues.put((String) e.getKey(), wrap(e.getValue()));
        }
    }

    public JSONObject(JSONTokener readFrom) throws JSONException {
        final Object o = readFrom.nextValue();
        if (!(o instanceof JSONObject)) throw Values.wrongType(o, "JSONObject");
        mValues.putAll(((JSONObject) o).mValues);
    }

    public JSONObject(String json) throws JSONException {
        this(new JSONTokener(json));
    }

    public JSONObject(JSONObject copyFrom, String[] names) throws JSONException {
        for (String name : names) {
            final Object v = copyFrom.opt(name);
            if (v != null) mValues.put(name, v);
        }
    }

    public int length() {
        return mValues.size();
    }

    private static String checkName(String name) throws JSONException {
        if (name == null) throw new JSONException("Names must be non-null");
        return name;
    }

    public JSONObject put(String name, boolean value) throws JSONException {
        mValues.put(checkName(name), value);
        return this;
    }

    public JSONObject put(String name, double value) throws JSONException {
        mValues.put(checkName(name), Values.checkFinite(value));
        return this;
    }

    public JSONObject put(String name, int value) throws JSONException {
        mValues.put(checkName(name), value);
        return this;
    }

    public JSONObject put(String name, long value) throws JSONException {
        mValues.put(checkName(name), value);
        return this;
    }

    /** A null value removes the mapping. */
    public JSONObject put(String name, Object value) throws JSONException {
        if (value == null) {
            mValues.remove(name);
            return this;
        }
        if (value instanceof Number) Values.checkFinite(((Number) value).doubleValue());
        mValues.put(checkName(name), value);
        return this;
    }

    public JSONObject putOpt(String name, Object value) throws JSONException {
        return name == null || value == null ? this : put(name, value);
    }

    public JSONObject accumulate(String name, Object value) throws JSONException {
        final Object current = mValues.get(checkName(name));
        if (current == null) return put(name, value);
        if (value instanceof Number) Values.checkFinite(((Number) value).doubleValue());
        if (current instanceof JSONArray) {
            ((JSONArray) current).put(value);
        } else {
            mValues.put(name, new JSONArray().put(current).put(value));
        }
        return this;
    }

    public JSONObject append(String name, Object value) throws JSONException {
        final Object current = mValues.get(checkName(name));
        if (current != null && !(current instanceof JSONArray)) throw new JSONException("Key " + name + " is not a JSONArray");
        final JSONArray array = current != null ? (JSONArray) current : new JSONArray();
        mValues.put(name, array);
        array.put(value);
        return this;
    }

    public Object remove(String name) {
        return mValues.remove(name);
    }

    public boolean isNull(String name) {
        final Object v = mValues.get(name);
        return v == null || v == NULL;
    }

    public boolean has(String name) {
        return mValues.containsKey(name);
    }

    public Object get(String name) throws JSONException {
        final Object v = mValues.get(name);
        if (v == null) throw new JSONException("No value for " + name);
        return v;
    }

    public Object opt(String name) {
        return mValues.get(name);
    }

    public boolean getBoolean(String name) throws JSONException {
        final Object v = get(name);
        final Boolean r = Values.toBoolean(v);
        if (r == null) throw Values.wrongType(name, v, "boolean");
        return r;
    }

    public boolean optBoolean(String name) {
        return optBoolean(name, false);
    }

    public boolean optBoolean(String name, boolean fallback) {
        final Boolean r = Values.toBoolean(opt(name));
        return r != null ? r : fallback;
    }

    public double getDouble(String name) throws JSONException {
        final Object v = get(name);
        final Double r = Values.toDouble(v);
        if (r == null) throw Values.wrongType(name, v, "double");
        return r;
    }

    public double optDouble(String name) {
        return optDouble(name, Double.NaN);
    }

    public double optDouble(String name, double fallback) {
        final Double r = Values.toDouble(opt(name));
        return r != null ? r : fallback;
    }

    public int getInt(String name) throws JSONException {
        final Object v = get(name);
        final Integer r = Values.toInteger(v);
        if (r == null) throw Values.wrongType(name, v, "int");
        return r;
    }

    public int optInt(String name) {
        return optInt(name, 0);
    }

    public int optInt(String name, int fallback) {
        final Integer r = Values.toInteger(opt(name));
        return r != null ? r : fallback;
    }

    public long getLong(String name) throws JSONException {
        final Object v = get(name);
        final Long r = Values.toLong(v);
        if (r == null) throw Values.wrongType(name, v, "long");
        return r;
    }

    public long optLong(String name) {
        return optLong(name, 0L);
    }

    public long optLong(String name, long fallback) {
        final Long r = Values.toLong(opt(name));
        return r != null ? r : fallback;
    }

    public String getString(String name) throws JSONException {
        return Values.toString(get(name));
    }

    public String optString(String name) {
        return optString(name, "");
    }

    public String optString(String name, String fallback) {
        final String r = Values.toString(opt(name));
        return r != null ? r : fallback;
    }

    public JSONArray getJSONArray(String name) throws JSONException {
        final Object v = get(name);
        if (v instanceof JSONArray) return (JSONArray) v;
        throw Values.wrongType(name, v, "JSONArray");
    }

    public JSONArray optJSONArray(String name) {
        final Object v = opt(name);
        return v instanceof JSONArray ? (JSONArray) v : null;
    }

    public JSONObject getJSONObject(String name) throws JSONException {
        final Object v = get(name);
        if (v instanceof JSONObject) return (JSONObject) v;
        throw Values.wrongType(name, v, "JSONObject");
    }

    public JSONObject optJSONObject(String name) {
        final Object v = opt(name);
        return v instanceof JSONObject ? (JSONObject) v : null;
    }

    public JSONArray toJSONArray(JSONArray names) throws JSONException {
        if (names == null || names.length() == 0) return null;
        final JSONArray out = new JSONArray();
        for (int i = 0; i < names.length(); i++) out.put(opt(Values.toString(names.opt(i))));
        return out;
    }

    public Iterator<String> keys() {
        return mValues.keySet().iterator();
    }

    /** Hidden. */
    public Set<String> keySet() {
        return mValues.keySet();
    }

    public JSONArray names() {
        return mValues.isEmpty() ? null : new JSONArray(mValues.keySet());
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
        out.object();
        for (Map.Entry<String, Object> e : mValues.entrySet()) out.key(e.getKey()).value(e.getValue());
        out.endObject();
    }

    public static String numberToString(Number number) throws JSONException {
        if (number == null) throw new JSONException("Number must be non-null");
        final double d = Values.checkFinite(number.doubleValue());
        if (number.equals(-0d)) return "-0";
        final long whole = number.longValue();
        return d == (double) whole ? Long.toString(whole) : number.toString();
    }

    public static String quote(String data) {
        final StringBuilder out = new StringBuilder();
        JSONStringer.quote(out, data == null ? "" : data);
        return out.toString();
    }

    /** Collections, maps and arrays become JSON's; java.* objects without a JSON form their text; null if it cannot be. */
    public static Object wrap(Object o) {
        if (o == null) return NULL;
        if (o instanceof JSONArray || o instanceof JSONObject || o.equals(NULL)) return o;
        try {
            if (o instanceof Collection) return new JSONArray((Collection<?>) o);
            if (o.getClass().isArray()) return new JSONArray(o);
            if (o instanceof Map) return new JSONObject((Map<?, ?>) o);
            if (o instanceof Boolean || o instanceof Number || o instanceof Character || o instanceof String) return o;
            if (o.getClass().getPackage() != null && o.getClass().getPackage().getName().startsWith("java.")) return o.toString();
        } catch (Exception ignored) {
        }
        return null;
    }
}
