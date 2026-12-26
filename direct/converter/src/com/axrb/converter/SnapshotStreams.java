package com.axrb.converter;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Label;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * Lets the java.io stream classes that Main.patchJdk wrote open the runtime's
 * snapshots of /proc and /sys: once their open(String, ...) has the host's
 * path, it continues
 * <pre>if (AxrbSnapshots.open(fd, path)) return;</pre>
 */
final class SnapshotStreams {
    private SnapshotStreams() {}

    static void patch(Path classes) throws IOException {
        for (String name : new String[] {"FileInputStream", "FileOutputStream", "RandomAccessFile"}) {
            Path file = classes.resolve("java/io/" + name + ".class");
            ClassReader reader = new ClassReader(Files.readAllBytes(file));
            ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
            int[] patched = {0};
            reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
                @Override
                public MethodVisitor visitMethod(int access, String method, String desc, String signature, String[] exceptions) {
                    MethodVisitor next = super.visitMethod(access, method, desc, signature, exceptions);
                    if (!method.equals("open") || !desc.startsWith("(Ljava/lang/String;") || (access & Opcodes.ACC_NATIVE) != 0) return next;
                    return new MethodVisitor(Opcodes.ASM9, next) {
                        private boolean mapped;

                        @Override
                        public void visitMethodInsn(int opcode, String owner, String called, String calledDesc, boolean itf) {
                            super.visitMethodInsn(opcode, owner, called, calledDesc, itf);
                            mapped = owner.equals("java/io/AxrbPaths");
                        }

                        @Override
                        public void visitVarInsn(int opcode, int local) {
                            super.visitVarInsn(opcode, local);
                            if (!mapped || opcode != Opcodes.ASTORE) return;
                            mapped = false;
                            ++patched[0];
                            Label other = new Label();
                            super.visitVarInsn(Opcodes.ALOAD, 0);
                            super.visitFieldInsn(Opcodes.GETFIELD, "java/io/" + name, "fd", "Ljava/io/FileDescriptor;");
                            super.visitVarInsn(Opcodes.ALOAD, 1);
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, "java/io/AxrbSnapshots", "open", "(Ljava/io/FileDescriptor;Ljava/lang/String;)Z", false);
                            super.visitJumpInsn(Opcodes.IFEQ, other);
                            super.visitInsn(Opcodes.RETURN);
                            super.visitLabel(other);
                            super.visitFrame(Opcodes.F_SAME, 0, null, 0, null);
                        }
                    };
                }
            }, 0);
            if (patched[0] != 1) throw new IOException(name + ": expected one path to become the host's, found " + patched[0]);
            Files.write(file, writer.toByteArray());
        }
    }
}
