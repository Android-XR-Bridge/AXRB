package android.util;

import java.io.Closeable;
import java.io.IOException;
import java.io.Writer;

/**
 * Streaming RFC 4627 writer. Strict mode requires a single top-level array or
 * object and rejects NaN and infinities; lenient mode allows both.
 */
public final class JsonWriter implements Closeable {
    private static final int EMPTY_DOCUMENT = 0;
    private static final int NONEMPTY_DOCUMENT = 1;
    private static final int EMPTY_ARRAY = 2;
    private static final int NONEMPTY_ARRAY = 3;
    private static final int EMPTY_OBJECT = 4;
    private static final int DANGLING_NAME = 5;
    private static final int NONEMPTY_OBJECT = 6;
    private static final int CLOSED = 7;

    private final Writer mOut;
    private int[] mStack = new int[32];
    private int mStackSize;
    private String mIndent;
    private String mSeparator = ":";
    private boolean mLenient;

    public JsonWriter(Writer out) {
        if (out == null) throw new NullPointerException("out == null");
        mOut = out;
        push(EMPTY_DOCUMENT);
    }

    /** Pretty-prints with the given indent per level; null or "" writes compact JSON. */
    public void setIndent(String indent) {
        if (indent == null || indent.isEmpty()) {
            mIndent = null;
            mSeparator = ":";
        } else {
            mIndent = indent;
            mSeparator = ": ";
        }
    }

    public void setLenient(boolean lenient) {
        mLenient = lenient;
    }

    public boolean isLenient() {
        return mLenient;
    }

    public JsonWriter beginArray() throws IOException {
        return open(EMPTY_ARRAY, '[');
    }

    public JsonWriter endArray() throws IOException {
        return close(EMPTY_ARRAY, NONEMPTY_ARRAY, ']');
    }

    public JsonWriter beginObject() throws IOException {
        return open(EMPTY_OBJECT, '{');
    }

    public JsonWriter endObject() throws IOException {
        return close(EMPTY_OBJECT, NONEMPTY_OBJECT, '}');
    }

    private JsonWriter open(int empty, char bracket) throws IOException {
        beforeValue(true);
        push(empty);
        mOut.write(bracket);
        return this;
    }

    private JsonWriter close(int empty, int nonempty, char bracket) throws IOException {
        int top = peek();
        if (top == DANGLING_NAME) throw new IllegalStateException("Dangling name");
        if (top != empty && top != nonempty) throw new IllegalStateException("Nesting problem");
        mStackSize--;
        if (top == nonempty) newline();
        mOut.write(bracket);
        return this;
    }

    public JsonWriter name(String name) throws IOException {
        if (name == null) throw new NullPointerException("name == null");
        int top = peek();
        if (top == NONEMPTY_OBJECT) {
            mOut.write(',');
        } else if (top != EMPTY_OBJECT) {
            throw new IllegalStateException("Nesting problem");
        }
        newline();
        mStack[mStackSize - 1] = DANGLING_NAME;
        string(name);
        return this;
    }

    public JsonWriter value(String value) throws IOException {
        if (value == null) return nullValue();
        beforeValue(false);
        string(value);
        return this;
    }

    public JsonWriter nullValue() throws IOException {
        beforeValue(false);
        mOut.write("null");
        return this;
    }

    public JsonWriter value(boolean value) throws IOException {
        beforeValue(false);
        mOut.write(value ? "true" : "false");
        return this;
    }

    public JsonWriter value(double value) throws IOException {
        if (!mLenient && (Double.isNaN(value) || Double.isInfinite(value))) {
            throw new IllegalArgumentException("Numeric values must be finite, but was " + value);
        }
        beforeValue(false);
        mOut.write(Double.toString(value));
        return this;
    }

    public JsonWriter value(long value) throws IOException {
        beforeValue(false);
        mOut.write(Long.toString(value));
        return this;
    }

    public JsonWriter value(Number value) throws IOException {
        if (value == null) return nullValue();
        String text = value.toString();
        if (!mLenient && (text.equals("-Infinity") || text.equals("Infinity") || text.equals("NaN"))) {
            throw new IllegalArgumentException("Numeric values must be finite, but was " + value);
        }
        beforeValue(false);
        mOut.write(text);
        return this;
    }

    public void flush() throws IOException {
        mOut.flush();
    }

    public void close() throws IOException {
        mOut.close();
        boolean complete = mStackSize == 1 && mStack[0] == NONEMPTY_DOCUMENT;
        mStackSize = 1;
        mStack[0] = CLOSED;
        if (!complete) throw new IOException("Incomplete document");
    }

    private void push(int scope) {
        if (mStackSize == mStack.length) mStack = java.util.Arrays.copyOf(mStack, mStackSize * 2);
        mStack[mStackSize++] = scope;
    }

    private int peek() {
        int top = mStack[mStackSize - 1];
        if (top == CLOSED) throw new IllegalStateException("JsonWriter is closed");
        return top;
    }

    private void beforeValue(boolean root) throws IOException {
        switch (peek()) {
            case EMPTY_DOCUMENT:
                if (!mLenient && !root) {
                    throw new IllegalStateException("JSON must start with an array or an object.");
                }
                mStack[mStackSize - 1] = NONEMPTY_DOCUMENT;
                break;
            case NONEMPTY_DOCUMENT:
                if (!mLenient) throw new IllegalStateException("JSON must have only one top-level value.");
                newline();
                break;
            case EMPTY_ARRAY:
                mStack[mStackSize - 1] = NONEMPTY_ARRAY;
                newline();
                break;
            case NONEMPTY_ARRAY:
                mOut.write(',');
                newline();
                break;
            case DANGLING_NAME:
                mOut.write(mSeparator);
                mStack[mStackSize - 1] = NONEMPTY_OBJECT;
                break;
            default:
                throw new IllegalStateException("Nesting problem");
        }
    }

    private void newline() throws IOException {
        if (mIndent == null) return;
        mOut.write('\n');
        for (int i = 1; i < mStackSize; i++) mOut.write(mIndent);
    }

    private void string(String value) throws IOException {
        mOut.write('"');
        int n = value.length();
        for (int i = 0; i < n; i++) {
            char c = value.charAt(i);
            switch (c) {
                case '"':
                case '\\':
                    mOut.write('\\');
                    mOut.write(c);
                    break;
                case '\t':
                    mOut.write("\\t");
                    break;
                case '\b':
                    mOut.write("\\b");
                    break;
                case '\n':
                    mOut.write("\\n");
                    break;
                case '\r':
                    mOut.write("\\r");
                    break;
                case '\f':
                    mOut.write("\\f");
                    break;
                case ' ':
                case ' ':
                    // Valid JSON, but line terminators in JavaScript.
                    mOut.write(String.format("\\u%04x", (int) c));
                    break;
                default:
                    if (c < 0x20) {
                        mOut.write(String.format("\\u%04x", (int) c));
                    } else {
                        mOut.write(c);
                    }
            }
        }
        mOut.write('"');
    }
}
