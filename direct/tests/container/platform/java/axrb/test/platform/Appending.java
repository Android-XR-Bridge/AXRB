package axrb.test.platform;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.Channels;
import java.nio.channels.FileChannel;
import java.nio.channels.ReadableByteChannel;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;

/** A channel that appends does so whatever position it is told, as pwrite does on Linux. Other channels write there. */
final class Appending {
    private Appending() {}

    static void check(File folder) throws Exception {
        final File file = new File(folder, "appending.txt");
        Files.write(file.toPath(), "0123456789".getBytes());
        try (FileOutputStream out = new FileOutputStream(file, true)) {
            channel(file, out.getChannel());
        }
        Files.write(file.toPath(), "0123456789".getBytes());
        try (FileChannel channel = FileChannel.open(file.toPath(), StandardOpenOption.APPEND)) {
            channel(file, channel);
        }
        // The parts of a file, joined with the position at which each belongs or simply with 0.
        final File part = new File(folder, "part.txt");
        for (boolean zero : new boolean[] {true, false}) {
            Files.write(file.toPath(), new byte[0]);
            for (String text : new String[] {"first ", "second ", "third"}) {
                Files.write(part.toPath(), text.getBytes());
                try (FileChannel in = new FileInputStream(part).getChannel(); FileChannel out = new FileOutputStream(file, true).getChannel()) {
                    same(out.transferFrom(in, zero ? 0 : out.size(), in.size()), (long) text.length());
                }
            }
            contains(file, "first second third");
        }
        // These do not append.
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write("0123456789".getBytes());
            same(out.getChannel().write(bytes("xy", true), 1), 2);
            same(out.getChannel().position(), 10L);
            contains(file, "0xy3456789");
        }
        try (RandomAccessFile out = new RandomAccessFile(file, "rw")) {
            same(out.getChannel().write(bytes("ab", false), 4), 2);
            same(out.getChannel().transferFrom(source("cd"), 9, 2), 2L);
            same(out.getChannel().position(), 0L);
            contains(file, "0xy3ab678cd");
        }
        same(part.delete() && file.delete(), true);
    }

    /** A channel that appends to a file with ten digits. */
    private static void channel(File file, FileChannel channel) throws Exception {
        same(channel.write(bytes("ab", false), 1), 2);
        contains(file, "0123456789ab");
        same(channel.write(bytes("cd", true), 0), 2);
        contains(file, "0123456789abcd");
        same(channel.transferFrom(source("ef"), 3, 2), 2L);
        contains(file, "0123456789abcdef");
        same(channel.write(bytes("gh", false)), 2);
        same(channel.write(new ByteBuffer[] {bytes("i", false), bytes("j", true)}), 2L);
        same(channel.position(), 20L);
        contains(file, "0123456789abcdefghij");
    }

    private static ByteBuffer bytes(String text, boolean direct) {
        final ByteBuffer buffer = direct ? ByteBuffer.allocateDirect(text.length()) : ByteBuffer.allocate(text.length());
        buffer.put(text.getBytes()).flip();
        return buffer;
    }

    private static ReadableByteChannel source(String text) {
        return Channels.newChannel(new ByteArrayInputStream(text.getBytes()));
    }

    private static void contains(File file, String expected) throws Exception {
        same(new String(Files.readAllBytes(file.toPath())), expected);
    }

    private static void same(Object got, Object expected) {
        if (!got.equals(expected)) throw new AssertionError("got " + got + ", expected " + expected);
    }

    public static void main(String[] arguments) throws Exception {
        check(new File(arguments[0]));
        System.out.println("ok");
    }
}
