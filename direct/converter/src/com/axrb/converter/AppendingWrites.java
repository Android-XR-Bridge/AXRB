package com.axrb.converter;

import java.io.IOException;
import java.net.URI;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Label;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * FileChannel.write(buffer, position) and transferFrom(source, position, count) of a file that was opened to append. On
 * Android, as on every Linux, they append: there pwrite takes no notice of the position then. The JDK for Windows writes
 * at the position, over what the file has there. So its method that writes at a position begins with
 * <pre>if (fdAccess.getAppend(fd)) position = -1;</pre>
 * which Windows' WriteFile takes as the end of the file.
 */
final class AppendingWrites {
    private static final String OWNER = "sun/nio/ch/FileDispatcherImpl", ACCESS = "jdk/internal/access/JavaIOFileDescriptorAccess";

    private AppendingWrites() {}

    /** Writes the class under `out`, if the JDK (`jdk` as in Main.patchJdk) is one for Windows. */
    static void patch(Path out, String jdk) throws IOException {
        final URI modules = URI.create("jrt:/");
        final FileSystem jrt = jdk == null ? FileSystems.getFileSystem(modules) : FileSystems.newFileSystem(modules, Map.of("java.home", jdk));
        if (!Files.exists(jrt.getPath("modules/java.base/java/io/WinNTFileSystem.class"))) return;
        final ClassReader reader = new ClassReader(Files.readAllBytes(jrt.getPath("modules/java.base/" + OWNER + ".class")));
        final ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        final int[] patched = {0};
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String method, String desc, String signature, String[] exceptions) {
                final MethodVisitor next = super.visitMethod(access, method, desc, signature, exceptions);
                // int pwrite(FileDescriptor fd, long address, int len, long position)
                if (!method.equals("pwrite") || !desc.equals("(Ljava/io/FileDescriptor;JIJ)I")) return next;
                ++patched[0];
                return new MethodVisitor(Opcodes.ASM9, next) {
                    @Override
                    public void visitCode() {
                        super.visitCode();
                        final Label write = new Label();
                        super.visitFieldInsn(Opcodes.GETSTATIC, OWNER, "fdAccess", "L" + ACCESS + ";");
                        super.visitVarInsn(Opcodes.ALOAD, 1);
                        super.visitMethodInsn(Opcodes.INVOKEINTERFACE, ACCESS, "getAppend", "(Ljava/io/FileDescriptor;)Z", true);
                        super.visitJumpInsn(Opcodes.IFEQ, write);
                        super.visitLdcInsn(-1L);
                        super.visitVarInsn(Opcodes.LSTORE, 5);
                        super.visitLabel(write);
                        super.visitFrame(Opcodes.F_SAME, 0, null, 0, null);
                    }
                };
            }
        }, 0);
        if (patched[0] != 1) throw new IOException(OWNER + ": expected one pwrite method, found " + patched[0]);
        final Path target = out.resolve(OWNER + ".class");
        Files.createDirectories(target.getParent());
        Files.write(target, writer.toByteArray());
    }
}
