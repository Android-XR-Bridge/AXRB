package android.util;

import java.nio.charset.StandardCharsets;

/** RFC 4648 Base64 with Android's flag set (line wrapping at 76 characters by default). */
public class Base64 {
    public static final int DEFAULT = 0;
    public static final int NO_PADDING = 1;
    public static final int NO_WRAP = 2;
    public static final int CRLF = 4;
    public static final int URL_SAFE = 8;
    /** Only meaningful for Base64OutputStream; ignored here. */
    public static final int NO_CLOSE = 16;

    private static final int LINE_LENGTH = 76;
    private static final byte[] STANDARD =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/".getBytes(StandardCharsets.US_ASCII);
    private static final byte[] WEB_SAFE =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_".getBytes(StandardCharsets.US_ASCII);
    private static final int SKIP = -1;  // line ends and everything else that is not of the alphabet
    private static final int PAD = -2;
    private static final int[] DECODE_STANDARD = decodeTable(STANDARD);
    private static final int[] DECODE_WEB_SAFE = decodeTable(WEB_SAFE);

    private Base64() {}

    private static int[] decodeTable(byte[] alphabet) {
        int[] t = new int[256];
        java.util.Arrays.fill(t, SKIP);
        for (int i = 0; i < alphabet.length; i++) t[alphabet[i]] = i;
        t['='] = PAD;
        return t;
    }

    public static byte[] decode(String str, int flags) {
        return decode(str.getBytes(StandardCharsets.ISO_8859_1), flags);
    }

    public static byte[] decode(byte[] input, int flags) {
        return decode(input, 0, input.length, flags);
    }

    /** @throws IllegalArgumentException if the input is not valid Base64 */
    public static byte[] decode(byte[] input, int offset, int len, int flags) {
        byte[] out = new byte[len * 3 / 4 + 3];
        try {
            return java.util.Arrays.copyOf(out, new Decoder(flags).process(input, offset, len, out, true));
        } catch (Base64DataException e) {
            throw new IllegalArgumentException(e.getMessage());
        }
    }

    public static String encodeToString(byte[] input, int flags) {
        return new String(encode(input, flags), StandardCharsets.US_ASCII);
    }

    public static String encodeToString(byte[] input, int offset, int len, int flags) {
        return new String(encode(input, offset, len, flags), StandardCharsets.US_ASCII);
    }

    public static byte[] encode(byte[] input, int flags) {
        return encode(input, 0, input.length, flags);
    }

    public static byte[] encode(byte[] input, int offset, int len, int flags) {
        byte[] alphabet = (flags & URL_SAFE) != 0 ? WEB_SAFE : STANDARD;
        boolean padding = (flags & NO_PADDING) == 0;
        boolean wrap = (flags & NO_WRAP) == 0;
        boolean crlf = (flags & CRLF) != 0;

        int chars = padding ? (len + 2) / 3 * 4 : (len * 4 + 2) / 3;
        int lines = wrap && chars > 0 ? (chars + LINE_LENGTH - 1) / LINE_LENGTH : 0;
        byte[] out = new byte[chars + lines * (crlf ? 2 : 1)];

        int op = 0;
        int col = 0;
        int end = offset + len;
        for (int i = offset; i < end; i += 3) {
            int n = Math.min(3, end - i);
            int b = (input[i] & 0xff) << 16;
            if (n > 1) b |= (input[i + 1] & 0xff) << 8;
            if (n > 2) b |= input[i + 2] & 0xff;
            int emit = n + 1;
            for (int k = 0; k < 4; k++) {
                byte ch;
                if (k < emit) {
                    ch = alphabet[(b >> (18 - 6 * k)) & 0x3f];
                } else if (padding) {
                    ch = '=';
                } else {
                    break;
                }
                out[op++] = ch;
                if (wrap && ++col == LINE_LENGTH) {
                    op = newline(out, op, crlf);
                    col = 0;
                }
            }
        }
        // Wrapped output always ends with a line terminator.
        if (wrap && col > 0) op = newline(out, op, crlf);
        return op == out.length ? out : java.util.Arrays.copyOf(out, op);
    }

    private static int newline(byte[] out, int op, boolean crlf) {
        if (crlf) out[op++] = '\r';
        out[op++] = '\n';
        return op;
    }

    /** Base64 in pieces, for the streams. */
    abstract static class Coder {
        /** The most bytes that `len` of them can become, with what is left from the piece before. */
        abstract int most(int len);

        /** The number of bytes written to `out`; `last` ends the text. */
        abstract int process(byte[] in, int off, int len, byte[] out, boolean last) throws Base64DataException;
    }

    static final class Decoder extends Coder {
        private final int[] mTable;
        private int mValue;
        private int mCount;  // characters collected in the current group of four; -1 after an error
        private int mPads;

        Decoder(int flags) {
            mTable = (flags & URL_SAFE) != 0 ? DECODE_WEB_SAFE : DECODE_STANDARD;
        }

        @Override
        int most(int len) {
            return len * 3 / 4 + 3;
        }

        @Override
        int process(byte[] in, int off, int len, byte[] out, boolean last) throws Base64DataException {
            final int[] table = mTable;
            int value = mValue, count = mCount, pads = mPads, op = 0;
            mCount = -1;
            if (count < 0) throw new Base64DataException("bad base-64");
            for (int i = off, end = off + len; i < end; ) {
                if (count == 0) {
                    for (; i + 4 <= end; i += 4, op += 3) {
                        value = table[in[i] & 0xff] << 18 | table[in[i + 1] & 0xff] << 12 | table[in[i + 2] & 0xff] << 6 | table[in[i + 3] & 0xff];
                        if (value < 0) break;
                        out[op] = (byte) (value >> 16);
                        out[op + 1] = (byte) (value >> 8);
                        out[op + 2] = (byte) value;
                    }
                    if (i == end) break;
                }
                final int v = table[in[i++] & 0xff];
                if (v == SKIP) continue;
                if (v == PAD ? count < 2 || pads == 4 - count : pads > 0) throw new Base64DataException("bad base-64");
                if (v == PAD) {
                    if (pads++ == 0) op = rest(value, count, out, op);
                    continue;
                }
                value = value << 6 | v;
                if (++count < 4) continue;
                out[op++] = (byte) (value >> 16);
                out[op++] = (byte) (value >> 8);
                out[op++] = (byte) value;
                count = 0;
            }
            if (last) {
                // The padding may be missing, but not a part of it.
                if (count == 1 || pads > 0 && pads < 4 - count) throw new Base64DataException("bad base-64");
                if (count > 1 && pads == 0) op = rest(value, count, out, op);
            }
            mValue = value;
            mCount = count;
            mPads = pads;
            return op;
        }

        private static int rest(int value, int count, byte[] out, int op) {
            if (count == 2) {
                out[op++] = (byte) (value >> 4);
            } else {
                out[op++] = (byte) (value >> 10);
                out[op++] = (byte) (value >> 2);
            }
            return op;
        }
    }

    static final class Encoder extends Coder {
        private final byte[] mAlphabet;
        private final int mFlags;
        private int mValue;
        private int mCount;  // bytes collected in the current group of three
        private int mColumn;

        Encoder(int flags) {
            mAlphabet = (flags & URL_SAFE) != 0 ? WEB_SAFE : STANDARD;
            mFlags = flags;
        }

        @Override
        int most(int len) {
            final int chars = (len / 3 + 2) * 4;
            return chars + (chars / LINE_LENGTH + 2) * 2;
        }

        @Override
        int process(byte[] in, int off, int len, byte[] out, boolean last) {
            int op = 0;
            for (int i = off; i < off + len; i++) {
                mValue = mValue << 8 | in[i] & 0xff;
                if (++mCount < 3) continue;
                mCount = 0;
                for (int shift = 18; shift >= 0; shift -= 6) out[op++] = mAlphabet[mValue >> shift & 0x3f];
                if ((mFlags & NO_WRAP) == 0 && (mColumn += 4) == LINE_LENGTH) op = newline(out, op, (mFlags & CRLF) != 0);
                if (mColumn == LINE_LENGTH) mColumn = 0;
            }
            // As on Android, a stream ends its last line only after an incomplete group.
            if (last && mCount > 0) {
                mValue <<= 8 * (3 - mCount);
                for (int k = 0; k <= mCount; k++) out[op++] = mAlphabet[mValue >> 18 - 6 * k & 0x3f];
                if ((mFlags & NO_PADDING) == 0) for (int k = mCount; k < 3; k++) out[op++] = '=';
                if ((mFlags & NO_WRAP) == 0) op = newline(out, op, (mFlags & CRLF) != 0);
                mCount = 0;
            }
            return op;
        }
    }
}
