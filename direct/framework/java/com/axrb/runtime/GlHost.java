package com.axrb.runtime;

import java.nio.Buffer;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.CharBuffer;
import java.nio.DoubleBuffer;
import java.nio.FloatBuffer;
import java.nio.IntBuffer;
import java.nio.LongBuffer;
import java.nio.ShortBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.concurrent.ConcurrentHashMap;

/**
 * The host's OpenGL ES and EGL (src/hle/libgles.cpp) for the Java API. A
 * command is called by number with all its arguments as 64-bit words: floats
 * as their bits, arrays and heap buffers as the address of a copy, which
 * lives until done().
 */
public final class GlHost {
    private GlHost() {}

    /** The number of a command, by which it is called. */
    public static native int find(String name);

    public static native long call(int command, long a, long b, long c, long d);

    public static native long call(int command, long a, long b, long c, long d, long e, long f, long g, long h, long i,
            long j, long k, long l, long m, long n, long o);

    /** The text at an address, "" where it ends; null for 0. */
    public static native String string(long address);

    /** Memory of the host as a direct buffer, null for 0. */
    private static native ByteBuffer map(long address, long length);

    private static native long address(Buffer direct);

    /** An EGL window for a surface; closeWindow() gives it back. */
    public static native long openWindow(android.view.Surface surface);

    public static native void closeWindow(long window);

    public static Buffer buffer(long address, int length) {
        final ByteBuffer b = map(address, length);
        return b == null ? null : b.order(ByteOrder.nativeOrder());
    }

    // --- copies ---------------------------------------------------------------

    private static final class Scratch {
        ByteBuffer block = allocate(1 << 16);
        long base = address(block);
        final ArrayList<ByteBuffer> outgrown = new ArrayList<ByteBuffer>();  // still in use by this command

        static ByteBuffer allocate(int size) {
            return ByteBuffer.allocateDirect(size).order(ByteOrder.nativeOrder());
        }

        /** Room for `size` bytes, at the block's position. */
        ByteBuffer room(int size) {
            final int at = (block.position() + 15) & ~15;
            if (at + size > block.capacity()) {
                outgrown.add(block);
                block = allocate(Math.max(size, 2 * block.capacity()));
                base = address(block);
            } else {
                block.position(at);
            }
            return block;
        }

        long take(int size) {
            final long at = base + block.position();
            block.position(block.position() + size);
            return at;
        }

        ByteBuffer at(long address, int size) {
            final long offset = address - base;
            if (offset >= 0 && offset + size <= block.capacity()) {
                final ByteBuffer b = block.duplicate().order(ByteOrder.nativeOrder());
                b.position((int) offset);
                return b;
            }
            return map(address, size).order(ByteOrder.nativeOrder());
        }
    }

    private static final ThreadLocal<Scratch> sScratch = new ThreadLocal<Scratch>() {
        @Override
        protected Scratch initialValue() {
            return new Scratch();
        }
    };

    /** Ends a command that was given copies. */
    public static void done() {
        final Scratch s = sScratch.get();
        s.block.position(0);
        if (!s.outgrown.isEmpty()) s.outgrown.clear();
    }

    private static int count(int length, int offset) {
        if (offset < 0 || offset > length) throw new IllegalArgumentException("offset " + offset + " of " + length);
        return length - offset;
    }

    public static long put(float[] a, int offset) {
        if (a == null) return 0;
        final int n = count(a.length, offset);
        final Scratch s = sScratch.get();
        s.room(4 * n).asFloatBuffer().put(a, offset, n);
        return s.take(4 * n);
    }

    public static long put(int[] a, int offset) {
        if (a == null) return 0;
        final int n = count(a.length, offset);
        final Scratch s = sScratch.get();
        s.room(4 * n).asIntBuffer().put(a, offset, n);
        return s.take(4 * n);
    }

    public static long put(long[] a, int offset) {
        if (a == null) return 0;
        final int n = count(a.length, offset);
        final Scratch s = sScratch.get();
        s.room(8 * n).asLongBuffer().put(a, offset, n);
        return s.take(8 * n);
    }

    public static long put(byte[] a, int offset) {
        if (a == null) return 0;
        final int n = count(a.length, offset);
        final Scratch s = sScratch.get();
        s.room(n).duplicate().put(a, offset, n);
        return s.take(n);
    }

    public static long put(boolean[] a, int offset) {
        if (a == null) return 0;
        final byte[] bytes = new byte[count(a.length, offset)];
        for (int i = 0; i < bytes.length; i++) bytes[i] = (byte) (a[offset + i] ? 1 : 0);
        return put(bytes, 0);
    }

    public static long put(String text) {
        if (text == null) return 0;
        final byte[] utf8 = text.getBytes(StandardCharsets.UTF_8);
        return put(java.util.Arrays.copyOf(utf8, utf8.length + 1), 0);
    }

    /** An array of pointers to the strings. */
    public static long put(String[] texts) {
        final long[] at = new long[texts.length];
        // The texts may outgrow the block: their addresses hold until done().
        for (int i = 0; i < at.length; i++) at[i] = put(texts[i]);
        return put(at, 0);
    }

    /** log2 of the size of a buffer's elements. */
    private static int shift(Buffer b) {
        if (b instanceof ByteBuffer) return 0;
        if (b instanceof ShortBuffer || b instanceof CharBuffer) return 1;
        return b instanceof LongBuffer || b instanceof DoubleBuffer ? 3 : 2;
    }

    /** What is at the buffer's position. */
    public static long put(Buffer b) {
        if (b == null) return 0;
        if (b.isDirect()) return address(b) + ((long) b.position() << shift(b));
        final int size = b.remaining() << shift(b);
        final Scratch s = sScratch.get();
        final ByteBuffer to = s.room(size).duplicate().order(ByteOrder.nativeOrder());
        if (b instanceof ByteBuffer) {
            to.put(((ByteBuffer) b).duplicate());
        } else if (b instanceof FloatBuffer) {
            to.asFloatBuffer().put(((FloatBuffer) b).duplicate());
        } else if (b instanceof IntBuffer) {
            to.asIntBuffer().put(((IntBuffer) b).duplicate());
        } else if (b instanceof ShortBuffer) {
            to.asShortBuffer().put(((ShortBuffer) b).duplicate());
        } else if (b instanceof LongBuffer) {
            to.asLongBuffer().put(((LongBuffer) b).duplicate());
        } else {
            throw new IllegalArgumentException("unsupported buffer: " + b);
        }
        return s.take(size);
    }

    /** For commands whose data is read by later ones. */
    public static long direct(Buffer b) {
        if (b != null && !b.isDirect()) throw new IllegalArgumentException("Must use a native order direct Buffer");
        return put(b);
    }

    private static final ConcurrentHashMap<Long, Buffer> sKept = new ConcurrentHashMap<Long, Buffer>();

    /** Keeps a vertex array's memory until the same array of this thread gets another. */
    public static void keep(int array, Buffer b) {
        final long key = Thread.currentThread().threadId() << 32 | array & 0xffffffffL;
        if (b != null) {
            sKept.put(key, b);
        } else {
            sKept.remove(key);
        }
    }

    public static void get(long from, float[] a, int offset) {
        if (from != 0) sScratch.get().at(from, 4 * (a.length - offset)).asFloatBuffer().get(a, offset, a.length - offset);
    }

    public static void get(long from, int[] a, int offset) {
        if (from != 0) sScratch.get().at(from, 4 * (a.length - offset)).asIntBuffer().get(a, offset, a.length - offset);
    }

    public static void get(long from, long[] a, int offset) {
        if (from != 0) sScratch.get().at(from, 8 * (a.length - offset)).asLongBuffer().get(a, offset, a.length - offset);
    }

    public static void get(long from, byte[] a, int offset) {
        if (from != 0) sScratch.get().at(from, a.length - offset).get(a, offset, a.length - offset);
    }

    public static void get(long from, boolean[] a, int offset) {
        if (from == 0) return;
        final byte[] bytes = new byte[a.length - offset];
        get(from, bytes, 0);
        for (int i = 0; i < bytes.length; i++) a[offset + i] = bytes[i] != 0;
    }

    /** Heap buffers get their copy back; direct ones were written to. */
    public static void get(long from, Buffer b) {
        if (from == 0 || b.isDirect()) return;
        final ByteBuffer at = sScratch.get().at(from, b.remaining() << shift(b));
        if (b instanceof ByteBuffer) {
            at.limit(at.position() + b.remaining());
            ((ByteBuffer) b).duplicate().put(at);
        } else if (b instanceof FloatBuffer) {
            ((FloatBuffer) b).duplicate().put(at.asFloatBuffer().limit(b.remaining()));
        } else if (b instanceof IntBuffer) {
            ((IntBuffer) b).duplicate().put(at.asIntBuffer().limit(b.remaining()));
        } else if (b instanceof ShortBuffer) {
            ((ShortBuffer) b).duplicate().put(at.asShortBuffer().limit(b.remaining()));
        } else if (b instanceof LongBuffer) {
            ((LongBuffer) b).duplicate().put(at.asLongBuffer().limit(b.remaining()));
        }
    }

    /** glGet*InfoLog and alike: (object, size, length, text). */
    public static String text(int command, int object) {
        final byte[] empty = new byte[1 << 15];
        final long at = put(empty, 0);
        call(command, object, empty.length, 0, at);
        final String text = string(at);
        done();
        return text;
    }
}
