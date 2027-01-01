package org.json;

import java.util.ArrayDeque;

/** Writes JSON text piece by piece; rejects an order that would not be JSON. */
public class JSONStringer {
    private enum Scope { EMPTY_ARRAY, ARRAY, EMPTY_OBJECT, KEY, OBJECT }

    private final StringBuilder mOut = new StringBuilder();
    private final ArrayDeque<Scope> mScopes = new ArrayDeque<>();
    private final String mIndent;

    public JSONStringer() {
        mIndent = null;
    }

    JSONStringer(int indentSpaces) {
        mIndent = " ".repeat(Math.max(0, indentSpaces));
    }

    public JSONStringer array() throws JSONException {
        return open(Scope.EMPTY_ARRAY, '[');
    }

    public JSONStringer endArray() throws JSONException {
        return close(Scope.EMPTY_ARRAY, Scope.ARRAY, ']');
    }

    public JSONStringer object() throws JSONException {
        return open(Scope.EMPTY_OBJECT, '{');
    }

    public JSONStringer endObject() throws JSONException {
        return close(Scope.EMPTY_OBJECT, Scope.OBJECT, '}');
    }

    private JSONStringer open(Scope scope, char bracket) throws JSONException {
        if (mScopes.isEmpty() && mOut.length() > 0) throw new JSONException("Nesting problem: multiple top-level roots");
        beforeValue();
        mScopes.push(scope);
        mOut.append(bracket);
        return this;
    }

    private JSONStringer close(Scope empty, Scope full, char bracket) throws JSONException {
        final Scope scope = mScopes.peek();
        if (scope != empty && scope != full) throw new JSONException("Nesting problem");
        mScopes.pop();
        if (scope == full) newline();
        mOut.append(bracket);
        return this;
    }

    private void newline() {
        if (mIndent == null) return;
        mOut.append('\n');
        for (int i = 0; i < mScopes.size(); i++) mOut.append(mIndent);
    }

    private void replace(Scope scope) {
        mScopes.pop();
        mScopes.push(scope);
    }

    private void beforeValue() throws JSONException {
        final Scope scope = mScopes.peek();
        if (scope == null) return;
        switch (scope) {
            case EMPTY_ARRAY:
                replace(Scope.ARRAY);
                newline();
                break;
            case ARRAY:
                mOut.append(',');
                newline();
                break;
            case KEY:
                mOut.append(mIndent == null ? ":" : ": ");
                replace(Scope.OBJECT);
                break;
            default:
                throw new JSONException("Nesting problem");
        }
    }

    public JSONStringer key(String name) throws JSONException {
        if (name == null) throw new JSONException("Names must be non-null");
        final Scope scope = mScopes.peek();
        if (scope == Scope.OBJECT) mOut.append(',');
        else if (scope != Scope.EMPTY_OBJECT) throw new JSONException("Nesting problem");
        newline();
        replace(Scope.KEY);
        quote(mOut, name);
        return this;
    }

    public JSONStringer value(Object value) throws JSONException {
        if (mScopes.isEmpty()) throw new JSONException("Nesting problem");
        if (value instanceof JSONArray) {
            ((JSONArray) value).writeTo(this);
        } else if (value instanceof JSONObject) {
            ((JSONObject) value).writeTo(this);
        } else {
            beforeValue();
            mOut.append(text(value));
        }
        return this;
    }

    public JSONStringer value(boolean value) throws JSONException {
        return value((Object) value);
    }

    public JSONStringer value(double value) throws JSONException {
        return value((Object) value);
    }

    public JSONStringer value(long value) throws JSONException {
        return value((Object) value);
    }

    static String text(Object value) throws JSONException {
        if (value == null || value == JSONObject.NULL) return "null";
        if (value instanceof Boolean || value instanceof JSONArray || value instanceof JSONObject) return value.toString();
        if (value instanceof Number) return JSONObject.numberToString((Number) value);
        return JSONObject.quote(value.toString());
    }

    static void quote(StringBuilder out, String s) {
        out.append('"');
        for (int i = 0; i < s.length(); i++) {
            final char c = s.charAt(i);
            switch (c) {
                case '"':
                case '\\':
                case '/':
                    out.append('\\').append(c);
                    break;
                case '\t':
                    out.append("\\t");
                    break;
                case '\b':
                    out.append("\\b");
                    break;
                case '\n':
                    out.append("\\n");
                    break;
                case '\r':
                    out.append("\\r");
                    break;
                case '\f':
                    out.append("\\f");
                    break;
                default:
                    if (c < 0x20) out.append(String.format("\\u%04x", (int) c));
                    else out.append(c);
            }
        }
        out.append('"');
    }

    @Override
    public String toString() {
        return mOut.length() == 0 ? null : mOut.toString();
    }
}
