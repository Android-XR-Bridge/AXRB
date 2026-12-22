package android.util;

import java.nio.charset.StandardCharsets;

/** RFC 4648 Base64 with Android's flag set (line wrapping at 76 characters by default). */
public class Base64 {
    public static final int DEFAULT = 0;
    public static final int NO_PADDING = 1;
    public static final int NO_WRAP = 2;
    public static final int CRLF = 4;
    public static final int URL_SAFE = 8;
    /** Only meaningful for Base64 streams; ignored here. */
    public static final int NO_CLOSE = 16;

    private static final int LINE_LENGTH = 76;
    private static final byte[] STANDARD =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/".getBytes(StandardCharsets.US_ASCII);
    private static final byte[] WEB_SAFE =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_".getBytes(StandardCharsets.US_ASCII);
    private static final int[] DECODE_STANDARD = decodeTable(STANDARD);
    private static final int[] DECODE_WEB_SAFE = decodeTable(WEB_SAFE);

    private Base64() {}

    private static int[] decodeTable(byte[] alphabet) {
        int[] t = new int[256];
        java.util.Arrays.fill(t, -1);
        for (int i = 0; i < alphabet.length; i++) t[alphabet[i]] = i;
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
        int[] table = (flags & URL_SAFE) != 0 ? DECODE_WEB_SAFE : DECODE_STANDARD;
        byte[] out = new byte[len * 3 / 4 + 3];
        int op = 0;
        int acc = 0;
        int quad = 0; // characters collected in the current group of four
        int pad = 0;
        for (int i = offset; i < offset + len; i++) {
            int c = input[i] & 0xff;
            if (c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
            if (c == '=') {
                pad++;
                continue;
            }
            int v = table[c];
            if (v < 0 || pad > 0) throw new IllegalArgumentException("bad base-64");
            acc = (acc << 6) | v;
            if (++quad == 4) {
                out[op++] = (byte) (acc >> 16);
                out[op++] = (byte) (acc >> 8);
                out[op++] = (byte) acc;
                acc = 0;
                quad = 0;
            }
        }
        switch (quad) {
            case 0:
                if (pad != 0) throw new IllegalArgumentException("bad base-64");
                break;
            case 2:
                if (pad > 2) throw new IllegalArgumentException("bad base-64");
                out[op++] = (byte) (acc >> 4);
                break;
            case 3:
                if (pad > 1) throw new IllegalArgumentException("bad base-64");
                out[op++] = (byte) (acc >> 10);
                out[op++] = (byte) (acc >> 2);
                break;
            default:
                throw new IllegalArgumentException("bad base-64");
        }
        return java.util.Arrays.copyOf(out, op);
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
}
