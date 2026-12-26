package com.axrb.converter;

import com.googlecode.d2j.converter.IR2JConverter;
import com.googlecode.dex2jar.ir.expr.BinopExpr;
import com.googlecode.dex2jar.ir.expr.Constant;
import com.googlecode.dex2jar.ir.expr.Exprs;
import com.googlecode.dex2jar.ir.expr.Value;
import com.googlecode.dex2jar.ir.expr.Value.VT;
import com.googlecode.dex2jar.ir.stmt.IfStmt;
import java.io.IOException;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

/**
 * Corrects dex2jar's comparisons with 0. The JVM has short jumps for them (ifgt and
 * so on: one value against 0), and dex2jar also takes them when the 0 is on the left,
 * but keeps the operator: `0 < n` became `n < 0`. D8 and R8 put the 0 on the right in
 * release builds, D8 leaves it in debug builds, and dex2jar itself makes such a
 * comparison when it puts the value of a variable in its place.
 */
public final class Comparisons {
    private static final String CONVERTER = Type.getInternalName(IR2JConverter.class), WRITES_JUMP = "reBuildJumpInstructions",
            JUMP = "(" + Type.getDescriptor(IfStmt.class);

    /** `0 < n` becomes `n > 0`. IR2JConverter calls this before it writes a jump. */
    public static void zeroLast(IfStmt jump) {
        Value zero = jump.op.getOp1(), other = jump.op.getOp2();
        if (!isZero(zero) || isZero(other)) return;
        final String type = ((BinopExpr) jump.op).type;
        switch (jump.op.vt) {
            case LT -> jump.op = Exprs.nGt(other, zero, type);
            case LE -> jump.op = Exprs.nGe(other, zero, type);
            case GT -> jump.op = Exprs.nLt(other, zero, type);
            case GE -> jump.op = Exprs.nLe(other, zero, type);
            default -> { }  // The sides of == and != do not matter.
        }
    }

    private static boolean isZero(Value value) {
        return value.vt == VT.CONSTANT && Integer.valueOf(0).equals(((Constant) value).value);
    }

    /** Makes the library of dex2jar that is args[0] (dex-translator) call zeroLast. */
    public static void main(String[] args) throws IOException {
        int[] calls = {0};
        try (FileSystem jar = FileSystems.newFileSystem(Path.of(args[0]))) {
            Path file = jar.getPath(CONVERTER + ".class");
            ClassReader reader = new ClassReader(Files.readAllBytes(file));
            ClassWriter writer = new ClassWriter(reader, 0);
            reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
                @Override
                public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                    MethodVisitor method = super.visitMethod(access, name, desc, signature, exceptions);
                    if (!name.equals(WRITES_JUMP) || !desc.startsWith(JUMP)) return method;
                    ++calls[0];
                    return new MethodVisitor(Opcodes.ASM9, method) {
                        @Override
                        public void visitCode() {
                            super.visitCode();
                            super.visitVarInsn(Opcodes.ALOAD, 1);
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, Type.getInternalName(Comparisons.class), "zeroLast", JUMP + ")V", false);
                        }
                    };
                }
            }, 0);
            if (calls[0] != 1) throw new IOException(args[0] + ": expected one " + WRITES_JUMP + " in " + CONVERTER + ", found " + calls[0]);
            Files.write(file, writer.toByteArray());
        }
        System.out.println("comparisons with 0 corrected in " + args[0]);
    }
}
