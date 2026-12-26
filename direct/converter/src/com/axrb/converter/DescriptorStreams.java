package com.axrb.converter;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;
import java.util.Set;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Label;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

/**
 * Lets the JDK's FileInputStream and FileOutputStream treat a FileDescriptor as Android's do. They work with a guest
 * descriptor that is no file (a pipe, a socket, a device), for which the JDK has no handle. Their methods begin with
 * <pre>if (AxrbDescriptors.isGuest(fd, closed, len)) return AxrbDescriptors.read(fd, b, off, len);</pre>
 * or, where FileInputStream only has a faster way than InputStream, with
 * <pre>if (AxrbDescriptors.isGuest(fd, closed)) return super.skip(n);</pre>
 * and AxrbDescriptors makes their channel (direct/framework/javabase). It also knows whether a stream closes the file.
 */
final class DescriptorStreams {
    private static final String HELPER = "java/io/AxrbDescriptors";
    private static final String DESCRIPTOR = "Ljava/io/FileDescriptor;";
    // Calls in the JDK's own code that AxrbDescriptors takes over.
    private static final Set<String> REPLACED = Set.of("sun/nio/ch/FileChannelImpl.open", "java/io/FileDescriptor.attach", "java/io/FileDescriptor.closeAll");
    private static final String CLOSEABLE = "Ljava/io/Closeable;";
    private static final Map<String, Set<String>> CALLS = Map.of(
            "FileInputStream", Set.of("read()I", "read([B)I", "read([BII)I", "available()I"),
            "FileOutputStream", Set.of("write(I)V", "write([B)V", "write([BII)V"));
    private static final Set<String> PLAIN =
            Set.of("skip(J)J", "readAllBytes()[B", "readNBytes(I)[B", "transferTo(Ljava/io/OutputStream;)J");

    private DescriptorStreams() {}

    /** Rewrites the two classes that Main.patchJdk has written under `out`. */
    static void patch(Path out) throws IOException {
        for (String name : CALLS.keySet()) {
            final Path file = out.resolve("java/io/" + name + ".class");
            Files.write(file, patch(name, Files.readAllBytes(file)));
        }
    }

    private static byte[] patch(String name, byte[] bytes) throws IOException {
        final Set<String> calls = CALLS.get(name);
        final Set<String> plain = name.equals("FileInputStream") ? PLAIN : Set.of();
        final String owner = "java/io/" + name;
        final int[] patched = {0, 0};
        final ClassReader reader = new ClassReader(bytes);
        final ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String method, String desc, String signature, String[] exceptions) {
                final MethodVisitor next = super.visitMethod(access, method, desc, signature, exceptions);
                final boolean call = calls.contains(method + desc), begins = call || plain.contains(method + desc);
                return new MethodVisitor(Opcodes.ASM9, next) {
                    @Override
                    public void visitCode() {
                        super.visitCode();
                        if (!begins) return;
                        ++patched[0];
                        final Label file = new Label();
                        field("fd", DESCRIPTOR);
                        field("closed", "Z");
                        if (method.equals("transferTo")) {
                            super.visitVarInsn(Opcodes.ALOAD, 1);
                            helper("isCopied", "(" + DESCRIPTOR + "ZLjava/io/OutputStream;)Z");
                        } else if (desc.startsWith("([BII)")) {
                            super.visitVarInsn(Opcodes.ILOAD, 3);
                            helper("isGuest", "(" + DESCRIPTOR + "ZI)Z");
                        } else if (desc.startsWith("([B)")) {
                            super.visitVarInsn(Opcodes.ALOAD, 1);
                            helper("isGuest", "(" + DESCRIPTOR + "Z[B)Z");
                        } else {
                            helper("isGuest", "(" + DESCRIPTOR + "Z)Z");
                        }
                        super.visitJumpInsn(Opcodes.IFEQ, file);
                        if (call) field("fd", DESCRIPTOR);
                        else super.visitVarInsn(Opcodes.ALOAD, 0);
                        int local = 1;
                        for (Type argument : Type.getArgumentTypes(desc)) {
                            super.visitVarInsn(argument.getOpcode(Opcodes.ILOAD), local);
                            local += argument.getSize();
                        }
                        if (call) helper(method, "(" + DESCRIPTOR + desc.substring(1));
                        else super.visitMethodInsn(Opcodes.INVOKESPECIAL, "java/io/InputStream", method, desc, false);
                        super.visitInsn(Type.getReturnType(desc).getOpcode(Opcodes.IRETURN));
                        super.visitLabel(file);
                        super.visitFrame(Opcodes.F_SAME, 0, null, 0, null);
                    }

                    private void field(String field, String type) {
                        super.visitVarInsn(Opcodes.ALOAD, 0);
                        super.visitFieldInsn(Opcodes.GETFIELD, owner, field, type);
                    }

                    private void helper(String name, String type) {
                        super.visitMethodInsn(Opcodes.INVOKESTATIC, HELPER, name, type, false);
                    }

                    @Override
                    public void visitMethodInsn(int opcode, String target, String called, String type, boolean itf) {
                        if (!REPLACED.contains(target + "." + called)) {
                            super.visitMethodInsn(opcode, target, called, type, itf);
                            return;
                        }
                        ++patched[1];
                        if (called.equals("closeAll")) super.visitVarInsn(Opcodes.ALOAD, 0);
                        helper(called, called.equals("open") ? type : "(" + DESCRIPTOR + (called.equals("attach") ? "" : CLOSEABLE) + CLOSEABLE + ")V");
                    }
                };
            }
        }, 0);
        // The calls: open, closeAll and, in two constructors, attach.
        if (patched[0] != calls.size() + plain.size() || patched[1] != 4) {
            throw new IOException(name + ": expected " + (calls.size() + plain.size()) + " methods and 4 calls, found " + patched[0] + " and " + patched[1]);
        }
        return writer.toByteArray();
    }
}
