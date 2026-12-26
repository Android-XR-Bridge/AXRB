package com.googlecode.d2j.asm;

import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;
import org.objectweb.asm.commons.InstructionAdapter;

/**
 * Loads each constant with the shortest instruction. This takes the place of dex2jar's
 * class of the same name, which wrote 0.0 for -0.0 because the two are ==: the
 * converter's jar comes before dex2jar's on the class path.
 */
public final class LdcOptimizeAdapter extends MethodVisitor {
    private final InstructionAdapter code;

    public LdcOptimizeAdapter(MethodVisitor next) {
        super(Opcodes.ASM9, next);
        code = new InstructionAdapter(next);
    }

    @Override
    public void visitLdcInsn(Object value) {
        switch (value) {
            case null -> code.aconst(null);
            case Integer i -> code.iconst(i);
            case Long l -> code.lconst(l);
            case Float f -> code.fconst(f);
            case Double d -> code.dconst(d);
            case Type type when type.getSort() > Type.VOID && type.getSort() < Type.ARRAY ->  // int.class and the like
                code.getstatic(box(type), "TYPE", "Ljava/lang/Class;");
            default -> super.visitLdcInsn(value);
        }
    }

    private static String box(Type primitive) {
        return switch (primitive.getSort()) {
            case Type.CHAR -> "java/lang/Character";
            case Type.INT -> "java/lang/Integer";
            default -> {
                String name = primitive.getClassName();
                yield "java/lang/" + Character.toUpperCase(name.charAt(0)) + name.substring(1);
            }
        };
    }
}
