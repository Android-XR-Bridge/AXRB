package org.json;

/**
 * Reads JSON text. As documented, it also takes comments, strings in single
 * quotes or none, 0x and 0 prefixes, ';' between values and '=' or '=>' after names.
 */
public class JSONTokener {
    private final String mIn;
    private int mAt;

    public JSONTokener(String in) {
        mIn = in != null && in.startsWith("\ufeff") ? in.substring(1) : in;
    }

    public Object nextValue() throws JSONException {
        final int c = nextClean0();
        switch (c) {
            case -1:
                throw syntaxError("End of input");
            case '{':
                return readObject();
            case '[':
                return readArray();
            case '\'':
            case '"':
                return nextString((char) c);
            default:
                mAt--;
                return readLiteral();
        }
    }

    private int nextClean0() throws JSONException {
        while (mAt < mIn.length()) {
            final char c = mIn.charAt(mAt++);
            switch (c) {
                case '\t':
                case ' ':
                case '\n':
                case '\r':
                    continue;
                case '#':
                    skipLine();
                    continue;
                case '/':
                    if (mAt == mIn.length()) return c;
                    if (mIn.charAt(mAt) == '*') {
                        final int end = mIn.indexOf("*/", mAt + 1);
                        if (end < 0) throw syntaxError("Unterminated comment");
                        mAt = end + 2;
                        continue;
                    }
                    if (mIn.charAt(mAt) == '/') {
                        skipLine();
                        continue;
                    }
                    return c;
                default:
                    return c;
            }
        }
        return -1;
    }

    private void skipLine() {
        while (mAt < mIn.length() && mIn.charAt(mAt) != '\n' && mIn.charAt(mAt) != '\r') mAt++;
        if (mAt < mIn.length()) mAt++;
    }

    public String nextString(char quote) throws JSONException {
        final StringBuilder out = new StringBuilder();
        while (mAt < mIn.length()) {
            final char c = mIn.charAt(mAt++);
            if (c == quote) return out.toString();
            if (c != '\\') {
                out.append(c);
                continue;
            }
            if (mAt == mIn.length()) throw syntaxError("Unterminated escape sequence");
            final char escaped = mIn.charAt(mAt++);
            switch (escaped) {
                case 'u':
                    if (mAt + 4 > mIn.length()) throw syntaxError("Unterminated escape sequence");
                    final String hex = mIn.substring(mAt, mAt + 4);
                    mAt += 4;
                    try {
                        out.append((char) Integer.parseInt(hex, 16));
                    } catch (NumberFormatException e) {
                        throw syntaxError("Invalid escape sequence: " + hex);
                    }
                    break;
                case 't':
                    out.append('\t');
                    break;
                case 'b':
                    out.append('\b');
                    break;
                case 'n':
                    out.append('\n');
                    break;
                case 'r':
                    out.append('\r');
                    break;
                case 'f':
                    out.append('\f');
                    break;
                default:
                    out.append(escaped);
            }
        }
        throw syntaxError("Unterminated string");
    }

    private Object readLiteral() throws JSONException {
        final String text = until("{}[]/\\:,=;# \t\f\n\r");
        if (text.isEmpty()) throw syntaxError("Expected literal value");
        if ("null".equalsIgnoreCase(text)) return JSONObject.NULL;
        if ("true".equalsIgnoreCase(text)) return Boolean.TRUE;
        if ("false".equalsIgnoreCase(text)) return Boolean.FALSE;
        if (text.indexOf('.') < 0) {
            int base = 10;
            String number = text;
            if (number.startsWith("0x") || number.startsWith("0X")) {
                number = number.substring(2);
                base = 16;
            } else if (number.startsWith("0") && number.length() > 1) {
                number = number.substring(1);
                base = 8;
            }
            try {
                final long value = Long.parseLong(number, base);
                if (value <= Integer.MAX_VALUE && value >= Integer.MIN_VALUE) return (int) value;
                return value;
            } catch (NumberFormatException ignored) {
            }
        }
        try {
            return Double.valueOf(text);
        } catch (NumberFormatException ignored) {
        }
        return text;
    }

    private String until(String excluded) {
        final int start = mAt;
        while (mAt < mIn.length() && excluded.indexOf(mIn.charAt(mAt)) < 0) mAt++;
        return mIn.substring(start, mAt);
    }

    private JSONObject readObject() throws JSONException {
        final JSONObject out = new JSONObject();
        final int first = nextClean0();
        if (first == '}') return out;
        if (first != -1) mAt--;
        while (true) {
            final Object name = nextValue();
            if (!(name instanceof String)) {
                if (name == JSONObject.NULL) throw syntaxError("Names cannot be null");
                throw syntaxError("Names must be strings, but " + name + " is of type " + name.getClass().getName());
            }
            final int separator = nextClean0();
            if (separator != ':' && separator != '=') throw syntaxError("Expected ':' after " + name);
            if (mAt < mIn.length() && mIn.charAt(mAt) == '>') mAt++;
            out.put((String) name, nextValue());
            switch (nextClean0()) {
                case '}':
                    return out;
                case ';':
                case ',':
                    continue;
                default:
                    throw syntaxError("Unterminated object");
            }
        }
    }

    private JSONArray readArray() throws JSONException {
        final JSONArray out = new JSONArray();
        boolean trailing = false;  // a separator before: an omitted value is null
        while (true) {
            switch (nextClean0()) {
                case -1:
                    throw syntaxError("Unterminated array");
                case ']':
                    if (trailing) out.put((Object) null);
                    return out;
                case ',':
                case ';':
                    out.put((Object) null);
                    trailing = true;
                    continue;
                default:
                    mAt--;
            }
            out.put(nextValue());
            switch (nextClean0()) {
                case ']':
                    return out;
                case ',':
                case ';':
                    trailing = true;
                    continue;
                default:
                    throw syntaxError("Unterminated array");
            }
        }
    }

    public JSONException syntaxError(String message) {
        return new JSONException(message + this);
    }

    @Override
    public String toString() {
        return " at character " + mAt + " of " + mIn;
    }

    public boolean more() {
        return mAt < mIn.length();
    }

    public char next() {
        return mAt < mIn.length() ? mIn.charAt(mAt++) : '\0';
    }

    public char next(char c) throws JSONException {
        final char got = next();
        if (got != c) throw syntaxError("Expected " + c + " but was " + got);
        return got;
    }

    public char nextClean() throws JSONException {
        final int c = nextClean0();
        return c == -1 ? '\0' : (char) c;
    }

    public String next(int length) throws JSONException {
        if (mAt + length > mIn.length()) throw syntaxError(length + " is out of bounds");
        final String out = mIn.substring(mAt, mAt + length);
        mAt += length;
        return out;
    }

    public String nextTo(String excluded) {
        if (excluded == null) throw new NullPointerException("excluded == null");
        return until(excluded + "\n\r").trim();
    }

    public String nextTo(char excluded) {
        return until(excluded + "\n\r").trim();
    }

    public void skipPast(String to) {
        final int at = mIn.indexOf(to, mAt);
        mAt = at < 0 ? mIn.length() : at + to.length();
    }

    public char skipTo(char to) {
        final int at = mIn.indexOf(to, mAt);
        if (at < 0) return '\0';
        mAt = at;
        return to;
    }

    public void back() {
        if (--mAt == -1) mAt = 0;
    }

    public static int dehexchar(char hex) {
        return Character.digit(hex, 16);
    }
}
