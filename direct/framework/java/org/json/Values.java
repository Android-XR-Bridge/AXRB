package org.json;

/** The conversions between JSON's types that the documentation of JSONObject promises. */
final class Values {
    private Values() {}

    static Boolean toBoolean(Object v) {
        if (v instanceof Boolean) return (Boolean) v;
        if (v instanceof String) {
            if ("true".equalsIgnoreCase((String) v)) return Boolean.TRUE;
            if ("false".equalsIgnoreCase((String) v)) return Boolean.FALSE;
        }
        return null;
    }

    static Double toDouble(Object v) {
        if (v instanceof Number) return ((Number) v).doubleValue();
        if (v instanceof String) {
            try {
                return Double.valueOf((String) v);
            } catch (NumberFormatException e) {
                return null;
            }
        }
        return null;
    }

    static Integer toInteger(Object v) {
        if (v instanceof Number) return ((Number) v).intValue();
        final Double d = toDouble(v);
        return d == null ? null : (Integer) (int) (double) d;
    }

    static Long toLong(Object v) {
        if (v instanceof Number) return ((Number) v).longValue();
        if (v instanceof String) {
            try {
                return Long.valueOf((String) v);
            } catch (NumberFormatException e) {
                final Double d = toDouble(v);
                return d == null ? null : (Long) (long) (double) d;
            }
        }
        return null;
    }

    static String toString(Object v) {
        return v == null ? null : v instanceof String ? (String) v : String.valueOf(v);
    }

    static double checkFinite(double d) throws JSONException {
        if (Double.isInfinite(d) || Double.isNaN(d)) throw new JSONException("Forbidden numeric value: " + d);
        return d;
    }

    static JSONException wrongType(Object where, Object value, String wanted) {
        if (value == null) return new JSONException("Value at " + where + " is null.");
        return new JSONException("Value " + value + " at " + where + " of type " + value.getClass().getName() + " cannot be converted to " + wanted);
    }

    static JSONException wrongType(Object value, String wanted) {
        if (value == null) return new JSONException("Value is null.");
        return new JSONException("Value " + value + " of type " + value.getClass().getName() + " cannot be converted to " + wanted);
    }
}
