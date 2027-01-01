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
 * Method.invoke, Field.get and Field.set as on Android: a public method or field may be used
 * by everybody, also when its class is not public (VerifyAccess in ART's runtime/reflection.cc).
 * The JDK asks for a public class too. Constructors stay as they are: there, Android asks for it as well.
 */
final class PublicMembers {
    private PublicMembers() {}

    /** Writes java.lang.reflect.AccessibleObject of the JDK in the directory `jdk` (null: the running one) to `out`. */
    static void patch(Path out, String jdk) throws IOException {
        final URI modules = URI.create("jrt:/");
        final FileSystem jrt = jdk == null ? FileSystems.getFileSystem(modules) : FileSystems.newFileSystem(modules, Map.of("java.home", jdk));
        final String name = "java/lang/reflect/AccessibleObject.class";
        final ClassReader reader = new ClassReader(Files.readAllBytes(jrt.getPath("modules", "java.base").resolve(name)));
        final ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        final int[] patched = {0};
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String method, String desc, String signature, String[] exceptions) {
                final MethodVisitor next = super.visitMethod(access, method, desc, signature, exceptions);
                if (!method.equals("checkAccess") || !desc.equals("(Ljava/lang/Class;Ljava/lang/Class;Ljava/lang/Class;I)V")) return next;
                ++patched[0];
                return new MethodVisitor(Opcodes.ASM9, next) {
                    @Override
                    public void visitCode() {
                        super.visitCode();
                        // if ((modifiers & PUBLIC) != 0 && !(this instanceof Constructor)) return;
                        final Label check = new Label();
                        super.visitVarInsn(Opcodes.ILOAD, 4);
                        super.visitInsn(Opcodes.ICONST_1);
                        super.visitInsn(Opcodes.IAND);
                        super.visitJumpInsn(Opcodes.IFEQ, check);
                        super.visitVarInsn(Opcodes.ALOAD, 0);
                        super.visitTypeInsn(Opcodes.INSTANCEOF, "java/lang/reflect/Constructor");
                        super.visitJumpInsn(Opcodes.IFNE, check);
                        super.visitInsn(Opcodes.RETURN);
                        super.visitLabel(check);
                        super.visitFrame(Opcodes.F_SAME, 0, null, 0, null);
                    }
                };
            }
        }, 0);
        if (patched[0] != 1) throw new IOException("AccessibleObject: expected one checkAccess method, found " + patched[0]);
        final Path target = out.resolve(name);
        Files.createDirectories(target.getParent());
        Files.write(target, writer.toByteArray());
    }
}
