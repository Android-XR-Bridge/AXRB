package com.axrb.converter;

import java.io.IOException;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * Programs an app starts (Runtime.exec, ProcessBuilder). Android's are not
 * here, and macOS and Linux have others under the same names: an app's "rm" or
 * "su" must not run on the user's own files. So there are none, as on a device
 * that lacks the program.
 */
final class Programs {
    private Programs() {}

    /**
     * Writes the JDK's own java.lang.ProcessImpl to `out`, with a start() that
     * finds no program. All else stays as this JDK's other classes expect it:
     * System.getenv reads a field of it. `jdk` is as for Main.patchJdk; one
     * for Windows is left alone.
     */
    static void patchJdk(Path out, String jdk) throws IOException {
        java.net.URI modules = java.net.URI.create("jrt:/");
        FileSystem jrt = jdk == null ? FileSystems.getFileSystem(modules) : FileSystems.newFileSystem(modules, Map.of("java.home", jdk));
        Path base = jrt.getPath("modules", "java.base");
        if (!Files.exists(base.resolve("java/io/UnixFileSystem.class"))) return;
        ClassReader reader = new ClassReader(Files.readAllBytes(base.resolve("java/lang/ProcessImpl.class")));
        ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        int[] patched = {0};
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                MethodVisitor code = super.visitMethod(access, name, desc, signature, exceptions);
                if (!name.equals("start") || (access & Opcodes.ACC_STATIC) == 0) return code;
                ++patched[0];
                code.visitCode();
                code.visitTypeInsn(Opcodes.NEW, "java/io/IOException");
                code.visitInsn(Opcodes.DUP);
                code.visitLdcInsn("error=2, No such file or directory");
                code.visitMethodInsn(Opcodes.INVOKESPECIAL, "java/io/IOException", "<init>", "(Ljava/lang/String;)V", false);
                code.visitInsn(Opcodes.ATHROW);
                code.visitMaxs(0, 0);
                code.visitEnd();
                return null;
            }
        }, 0);
        if (patched[0] != 1) throw new IOException("ProcessImpl: expected one static start method, found " + patched[0]);
        Path target = out.resolve("java/lang/ProcessImpl.class");
        Files.createDirectories(target.getParent());
        Files.write(target, writer.toByteArray());
    }
}
