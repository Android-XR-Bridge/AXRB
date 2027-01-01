package android.util;

import java.io.Closeable;
import java.io.EOFException;
import java.io.IOException;
import java.io.Reader;

/**
 * Streaming RFC 4627 reader. Lenient mode additionally accepts comments (//, #,
 * block comments), unquoted and single-quoted strings and names, '=' or '=>'
 * after names, ';' as separator, empty array elements (read as null), any
 * top-level value and several top-level values.
 */
public final class JsonReader implements Closeable {
    private static final int EMPTY_DOCUMENT = 0;
    private static final int NONEMPTY_DOCUMENT = 1;
    private static final int EMPTY_ARRAY = 2;
    private static final int NONEMPTY_ARRAY = 3;
    private static final int EMPTY_OBJECT = 4;
    private static final int DANGLING_NAME = 5;
    private static final int NONEMPTY_OBJECT = 6;
    private static final int CLOSED = 7;

    private final Reader mIn;
    private boolean mLenient;

    private final char[] mBuf = new char[1024];
    private int mPos;
    private int mLimit;
    private int mLine = 1;
    private int mLineStart; // buffer index where the current line starts (may be negative)

    private int[] mStack = new int[32];
    private int mStackSize;

    private JsonToken mToken; // peeked token, or null
    private String mName; // text of a peeked NAME
    private String mValue; // text of a peeked STRING, NUMBER, BOOLEAN or NULL

    public JsonReader(Reader in) {
        if (in == null) throw new NullPointerException("in == null");
        mIn = in;
        push(EMPTY_DOCUMENT);
    }

    public void setLenient(boolean lenient) {
        mLenient = lenient;
    }

    public boolean isLenient() {
        return mLenient;
    }

    public void beginArray() throws IOException {
        expect(JsonToken.BEGIN_ARRAY);
    }

    public void endArray() throws IOException {
        expect(JsonToken.END_ARRAY);
    }

    public void beginObject() throws IOException {
        expect(JsonToken.BEGIN_OBJECT);
    }

    public void endObject() throws IOException {
        expect(JsonToken.END_OBJECT);
    }

    private void expect(JsonToken expected) throws IOException {
        JsonToken t = peek();
        if (t != expected) throw new IllegalStateException("Expected " + expected + " but was " + t);
        advance();
    }

    public boolean hasNext() throws IOException {
        JsonToken t = peek();
        return t != JsonToken.END_OBJECT && t != JsonToken.END_ARRAY && t != JsonToken.END_DOCUMENT;
    }

    public JsonToken peek() throws IOException {
        if (mToken != null) return mToken;
        switch (mStack[mStackSize - 1]) {
            case EMPTY_DOCUMENT: {
                mStack[mStackSize - 1] = NONEMPTY_DOCUMENT;
                JsonToken t = nextValue();
                if (!mLenient && t != JsonToken.BEGIN_ARRAY && t != JsonToken.BEGIN_OBJECT) {
                    throw syntaxError("Expected JSON document to start with '[' or '{'");
                }
                return t;
            }
            case EMPTY_ARRAY:
                return nextInArray(true);
            case NONEMPTY_ARRAY:
                return nextInArray(false);
            case EMPTY_OBJECT:
                return nextInObject(true);
            case DANGLING_NAME:
                return objectValue();
            case NONEMPTY_OBJECT:
                return nextInObject(false);
            case NONEMPTY_DOCUMENT: {
                int c = nextNonWhitespace(false);
                if (c == -1) return mToken = JsonToken.END_DOCUMENT;
                checkLenient();
                mPos--;
                return nextValue();
            }
            default:
                throw new IllegalStateException("JsonReader is closed");
        }
    }

    private void advance() {
        mToken = null;
        mName = null;
        mValue = null;
    }

    public String nextName() throws IOException {
        if (peek() != JsonToken.NAME) throw new IllegalStateException("Expected a name but was " + peek());
        String result = mName;
        advance();
        return result;
    }

    /** Returns a string value; numbers are returned in their literal form. */
    public String nextString() throws IOException {
        JsonToken t = peek();
        if (t != JsonToken.STRING && t != JsonToken.NUMBER) {
            throw new IllegalStateException("Expected a string but was " + t);
        }
        String result = mValue;
        advance();
        return result;
    }

    public boolean nextBoolean() throws IOException {
        if (peek() != JsonToken.BOOLEAN) throw new IllegalStateException("Expected a boolean but was " + mToken);
        boolean result = mValue.equalsIgnoreCase("true");
        advance();
        return result;
    }

    public void nextNull() throws IOException {
        if (peek() != JsonToken.NULL) throw new IllegalStateException("Expected null but was " + mToken);
        advance();
    }

    /** Parses a NUMBER, or a STRING holding a number. */
    public double nextDouble() throws IOException {
        String text = numberText("a double");
        double result = Double.parseDouble(text);
        if (!mLenient && (Double.isNaN(result) || Double.isInfinite(result))) {
            throw new NumberFormatException("JSON forbids NaN and infinities: " + result + location());
        }
        advance();
        return result;
    }

    public long nextLong() throws IOException {
        String text = numberText("a long");
        long result;
        try {
            result = Long.parseLong(text);
        } catch (NumberFormatException e) {
            double d = Double.parseDouble(text);
            if (!(d >= -0x1p63 && d < 0x1p63) || d != Math.rint(d)) throw new NumberFormatException(text);
            result = (long) d;
        }
        advance();
        return result;
    }

    public int nextInt() throws IOException {
        String text = numberText("an int");
        int result;
        try {
            result = Integer.parseInt(text);
        } catch (NumberFormatException e) {
            double d = Double.parseDouble(text);
            if (!(d >= Integer.MIN_VALUE && d <= Integer.MAX_VALUE) || d != Math.rint(d)) {
                throw new NumberFormatException(text);
            }
            result = (int) d;
        }
        advance();
        return result;
    }

    private String numberText(String what) throws IOException {
        JsonToken t = peek();
        if (t != JsonToken.STRING && t != JsonToken.NUMBER) {
            throw new IllegalStateException("Expected " + what + " but was " + t);
        }
        return mValue;
    }

    /** Skips the next value, including nested arrays and objects; a pending name is skipped with it. */
    public void skipValue() throws IOException {
        JsonToken first = peek();
        if (first == JsonToken.END_ARRAY || first == JsonToken.END_OBJECT || first == JsonToken.END_DOCUMENT) {
            throw new IllegalStateException("Expected a value but was " + first);
        }
        int depth = 0;
        for (;;) {
            JsonToken t = peek();
            advance();
            if (t == JsonToken.BEGIN_ARRAY || t == JsonToken.BEGIN_OBJECT) {
                depth++;
            } else if (t == JsonToken.END_ARRAY || t == JsonToken.END_OBJECT) {
                depth--;
            } else if (t == JsonToken.NAME) {
                continue; // its value follows
            }
            if (depth == 0) return;
        }
    }

    public void close() throws IOException {
        advance();
        mStackSize = 1;
        mStack[0] = CLOSED;
        mIn.close();
    }

    @Override
    public String toString() {
        return "JsonReader" + location();
    }

    // --- scopes -----------------------------------------------------------------

    private void push(int scope) {
        if (mStackSize == mStack.length) mStack = java.util.Arrays.copyOf(mStack, mStackSize * 2);
        mStack[mStackSize++] = scope;
    }

    private JsonToken nextInArray(boolean first) throws IOException {
        if (first) {
            mStack[mStackSize - 1] = NONEMPTY_ARRAY;
        } else {
            switch (nextNonWhitespace(true)) {
                case ']':
                    mStackSize--;
                    return mToken = JsonToken.END_ARRAY;
                case ';':
                    checkLenient();
                    break;
                case ',':
                    break;
                default:
                    throw syntaxError("Unterminated array");
            }
        }
        int c = nextNonWhitespace(true);
        if (c == ']' && first) {
            mStackSize--;
            return mToken = JsonToken.END_ARRAY;
        }
        if (c == ']' || c == ',' || c == ';') {
            // An empty element: null in lenient mode.
            checkLenient();
            mPos--;
            mValue = "null";
            return mToken = JsonToken.NULL;
        }
        mPos--;
        return nextValue();
    }

    private JsonToken nextInObject(boolean first) throws IOException {
        int c = nextNonWhitespace(true);
        if (first) {
            if (c == '}') {
                mStackSize--;
                return mToken = JsonToken.END_OBJECT;
            }
            mPos--;
        } else {
            switch (c) {
                case '}':
                    mStackSize--;
                    return mToken = JsonToken.END_OBJECT;
                case ';':
                    checkLenient();
                    break;
                case ',':
                    break;
                default:
                    throw syntaxError("Unterminated object");
            }
        }
        c = nextNonWhitespace(true);
        switch (c) {
            case '\'':
                checkLenient();
                mName = nextQuoted('\'');
                break;
            case '"':
                mName = nextQuoted('"');
                break;
            default:
                checkLenient();
                mPos--;
                mName = nextLiteral();
                if (mName.isEmpty()) throw syntaxError("Expected name");
        }
        mStack[mStackSize - 1] = DANGLING_NAME;
        return mToken = JsonToken.NAME;
    }

    private JsonToken objectValue() throws IOException {
        switch (nextNonWhitespace(true)) {
            case ':':
                break;
            case '=':
                checkLenient();
                if ((mPos < mLimit || fill(1)) && mBuf[mPos] == '>') mPos++;
                break;
            default:
                throw syntaxError("Expected ':'");
        }
        mStack[mStackSize - 1] = NONEMPTY_OBJECT;
        return nextValue();
    }

    private JsonToken nextValue() throws IOException {
        int c = nextNonWhitespace(true);
        switch (c) {
            case '{':
                push(EMPTY_OBJECT);
                return mToken = JsonToken.BEGIN_OBJECT;
            case '[':
                push(EMPTY_ARRAY);
                return mToken = JsonToken.BEGIN_ARRAY;
            case '\'':
                checkLenient();
                mValue = nextQuoted('\'');
                return mToken = JsonToken.STRING;
            case '"':
                mValue = nextQuoted('"');
                return mToken = JsonToken.STRING;
            default:
                mPos--;
                mValue = nextLiteral();
                if (mValue.isEmpty()) throw syntaxError("Expected literal value");
                mToken = literalType(mValue);
                if (mToken == JsonToken.STRING) checkLenient();
                return mToken;
        }
    }

    private JsonToken literalType(String s) {
        if (mLenient ? s.equalsIgnoreCase("null") : s.equals("null")) return JsonToken.NULL;
        if (mLenient ? s.equalsIgnoreCase("true") || s.equalsIgnoreCase("false") : s.equals("true") || s.equals("false")) {
            return JsonToken.BOOLEAN;
        }
        return isJsonNumber(s) ? JsonToken.NUMBER : JsonToken.STRING;
    }

    /** -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)? */
    private static boolean isJsonNumber(String s) {
        int i = 0;
        int n = s.length();
        if (i < n && s.charAt(i) == '-') i++;
        if (i >= n) return false;
        if (s.charAt(i) == '0') {
            i++;
        } else if (isDigit(s.charAt(i))) {
            while (i < n && isDigit(s.charAt(i))) i++;
        } else {
            return false;
        }
        if (i < n && s.charAt(i) == '.') {
            i++;
            int start = i;
            while (i < n && isDigit(s.charAt(i))) i++;
            if (i == start) return false;
        }
        if (i < n && (s.charAt(i) == 'e' || s.charAt(i) == 'E')) {
            i++;
            if (i < n && (s.charAt(i) == '+' || s.charAt(i) == '-')) i++;
            int start = i;
            while (i < n && isDigit(s.charAt(i))) i++;
            if (i == start) return false;
        }
        return i == n;
    }

    private static boolean isDigit(char c) {
        return c >= '0' && c <= '9';
    }

    // --- characters ---------------------------------------------------------------

    /** Makes at least {@code minimum} characters available from mPos on; false at end of input. */
    private boolean fill(int minimum) throws IOException {
        if (mPos > 0) {
            System.arraycopy(mBuf, mPos, mBuf, 0, mLimit - mPos);
            mLimit -= mPos;
            mLineStart -= mPos;
            mPos = 0;
        }
        while (mLimit < minimum) {
            int n = mIn.read(mBuf, mLimit, mBuf.length - mLimit);
            if (n == -1) return false;
            mLimit += n;
        }
        return true;
    }

    private void newLine(int indexAfterNewline) {
        mLine++;
        mLineStart = indexAfterNewline;
    }

    private int nextNonWhitespace(boolean throwOnEof) throws IOException {
        for (;;) {
            if (mPos == mLimit && !fill(1)) {
                if (throwOnEof) throw new EOFException("End of input" + location());
                return -1;
            }
            char c = mBuf[mPos++];
            switch (c) {
                case '\n':
                    newLine(mPos);
                    continue;
                case ' ':
                case '\r':
                case '\t':
                    continue;
                case '/':
                    if (mPos == mLimit && !fill(1)) return c;
                    checkLenient();
                    if (mBuf[mPos] == '*') {
                        mPos++;
                        skipBlockComment();
                        continue;
                    } else if (mBuf[mPos] == '/') {
                        mPos++;
                        skipToEndOfLine();
                        continue;
                    }
                    return c;
                case '#':
                    checkLenient();
                    skipToEndOfLine();
                    continue;
                default:
                    return c;
            }
        }
    }

    private void skipToEndOfLine() throws IOException {
        while (mPos < mLimit || fill(1)) {
            char c = mBuf[mPos++];
            if (c == '\n') {
                newLine(mPos);
                return;
            }
            if (c == '\r') return;
        }
    }

    private void skipBlockComment() throws IOException {
        for (;;) {
            if (mPos + 1 >= mLimit && !fill(2)) throw syntaxError("Unterminated comment");
            char c = mBuf[mPos];
            if (c == '*' && mBuf[mPos + 1] == '/') {
                mPos += 2;
                return;
            }
            mPos++;
            if (c == '\n') newLine(mPos);
        }
    }

    private String nextQuoted(char quote) throws IOException {
        StringBuilder sb = new StringBuilder();
        for (;;) {
            if (mPos == mLimit && !fill(1)) throw syntaxError("Unterminated string");
            char c = mBuf[mPos++];
            if (c == quote) return sb.toString();
            if (c == '\\') {
                sb.append(readEscape());
            } else {
                if (c == '\n') newLine(mPos);
                sb.append(c);
            }
        }
    }

    private char readEscape() throws IOException {
        if (mPos == mLimit && !fill(1)) throw syntaxError("Unterminated escape sequence");
        char c = mBuf[mPos++];
        switch (c) {
            case 'u': {
                if (mPos + 4 > mLimit && !fill(4)) throw syntaxError("Unterminated escape sequence");
                int v = 0;
                for (int i = 0; i < 4; i++) {
                    int d = Character.digit(mBuf[mPos + i], 16);
                    if (d < 0) throw new NumberFormatException("\\u" + new String(mBuf, mPos, 4) + location());
                    v = (v << 4) | d;
                }
                mPos += 4;
                return (char) v;
            }
            case 't':
                return '\t';
            case 'b':
                return '\b';
            case 'n':
                return '\n';
            case 'r':
                return '\r';
            case 'f':
                return '\f';
            case '"':
            case '\\':
            case '/':
                return c;
            case '\'':
                return c;
            case '\n':
                newLine(mPos);
                checkLenient();
                return c;
            default:
                checkLenient();
                return c;
        }
    }

    /** An unquoted literal, up to the next structural character, whitespace or comment start. */
    private String nextLiteral() throws IOException {
        StringBuilder sb = new StringBuilder();
        for (;;) {
            if (mPos == mLimit && !fill(1)) return sb.toString();
            char c = mBuf[mPos];
            switch (c) {
                case '/':
                case '\\':
                case ';':
                case '#':
                case '=':
                    checkLenient();
                    // fall through
                case '{':
                case '}':
                case '[':
                case ']':
                case ':':
                case ',':
                case ' ':
                case '\t':
                case '\f':
                case '\r':
                case '\n':
                    return sb.toString();
                default:
                    sb.append(c);
                    mPos++;
            }
        }
    }

    private void checkLenient() throws IOException {
        if (!mLenient) throw syntaxError("Use JsonReader.setLenient(true) to accept malformed JSON");
    }

    private IOException syntaxError(String message) {
        return new MalformedJsonException(message + location());
    }

    private String location() {
        return " at line " + mLine + " column " + (mPos - mLineStart + 1);
    }
}
