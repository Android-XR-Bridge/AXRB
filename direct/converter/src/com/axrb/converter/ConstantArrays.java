package com.axrb.converter;

import com.googlecode.dex2jar.ir.IrMethod;
import com.googlecode.dex2jar.ir.expr.Exprs;
import com.googlecode.dex2jar.ir.expr.Local;
import com.googlecode.dex2jar.ir.expr.TypeExpr;
import com.googlecode.dex2jar.ir.expr.Value;
import com.googlecode.dex2jar.ir.expr.Value.VT;
import com.googlecode.dex2jar.ir.stmt.AssignStmt;
import com.googlecode.dex2jar.ir.stmt.Stmt;
import com.googlecode.dex2jar.ir.stmt.Stmt.ST;
import com.googlecode.dex2jar.ir.ts.AggTransformer;
import com.googlecode.dex2jar.ir.ts.Cfg;
import com.googlecode.dex2jar.ir.ts.array.FillArrayTransformer;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayDeque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Queue;
import java.util.Set;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

/**
 * dex2jar's FillArrayTransformer without its mistake. That one moves an array with
 * all its elements to the only place that uses it, also into a loop: each round then
 * got a new array and never saw what the one before had written into it. This one
 * leaves an array where it was made if the place can be reached again without it
 * being made again.
 */
public final class ConstantArrays extends FillArrayTransformer {
    /** dex2jar's classes, and what Dex2Asm uses instead of them. */
    private static final Map<String, String> OURS = Map.of(
            Type.getInternalName(FillArrayTransformer.class), Type.getInternalName(ConstantArrays.class),
            Type.getInternalName(AggTransformer.class), Type.getInternalName(BoxedNumbers.class));

    @Override
    public boolean transformReportChanged(IrMethod method) {
        Map<TypeExpr, Value> sizes = new HashMap<>();
        // It leaves arrays alone whose size is not a constant.
        for (TypeExpr array : toKeep(method)) sizes.put(array, array.getOp());
        for (TypeExpr array : sizes.keySet()) array.setOp(Exprs.nLocal(-1));
        try {
            return super.transformReportChanged(method);
        } finally {
            sizes.forEach(TypeExpr::setOp);
        }
    }

    private static Set<TypeExpr> toKeep(IrMethod method) {
        Map<Local, Stmt> made = new HashMap<>(), used = new HashMap<>();
        for (Stmt s : method.stmts)
            if (s.st == ST.ASSIGN && s.getOp1().vt == VT.LOCAL && s.getOp2().vt == VT.NEW_ARRAY) made.put((Local) s.getOp1(), s);
        Set<TypeExpr> keep = new HashSet<>();
        if (made.isEmpty()) return keep;
        Set<Local> often = new HashSet<>();  // They stay where they are in any case.
        for (Stmt s : method.stmts) {
            final Value filled = s.st == ST.FILL_ARRAY_DATA ? s.getOp1() : s.st == ST.ASSIGN && s.getOp1().vt == VT.ARRAY ? s.getOp1().getOp1() : null;
            Cfg.travel(s, new Cfg.TravelCallBack() {
                @Override
                public Value onAssign(Local v, AssignStmt as) {
                    return v;
                }

                @Override
                public Value onUse(Local v) {
                    if (v != filled && made.containsKey(v) && used.put(v, s) != null) often.add(v);
                    return v;
                }
            }, false);
        }
        used.keySet().removeAll(often);
        if (used.isEmpty()) return keep;
        Cfg.createCFG(method);
        used.forEach((array, use) -> {
            if (repeats(use, made.get(array))) keep.add((TypeExpr) made.get(array).getOp2());
        });
        return keep;
    }

    /** Whether a way leads from `use` back to it that does not pass `made`. Every way to `use` passes `made`, so this looks at what is between them. */
    static boolean repeats(Stmt use, Stmt made) {
        Set<Stmt> seen = new HashSet<>();
        Queue<Stmt> open = new ArrayDeque<>();
        for (Stmt at = use; at != null; at = open.poll()) {
            for (Stmt from : at.cfgFroms) {
                if (from == use) return true;
                if (from != made && seen.add(from)) open.add(from);
            }
        }
        return false;
    }

    /** Makes the library of dex2jar that is args[0] (dex-translator) use this class and BoxedNumbers. */
    public static void main(String[] args) {
        int[] replaced = {0};
        try (FileSystem jar = FileSystems.newFileSystem(Path.of(args[0]))) {
            Path file = jar.getPath("com/googlecode/d2j/dex/Dex2Asm.class");
            ClassReader reader = new ClassReader(Files.readAllBytes(file));
            ClassWriter writer = new ClassWriter(reader, 0);
            reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
                @Override
                public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                    return new MethodVisitor(Opcodes.ASM9, super.visitMethod(access, name, desc, signature, exceptions)) {
                        @Override
                        public void visitTypeInsn(int opcode, String type) {
                            super.visitTypeInsn(opcode, opcode == Opcodes.NEW ? OURS.getOrDefault(type, type) : type);
                        }

                        @Override
                        public void visitMethodInsn(int opcode, String owner, String mname, String mdesc, boolean itf) {
                            final boolean made = OURS.containsKey(owner) && mname.equals("<init>");
                            if (made) ++replaced[0];
                            super.visitMethodInsn(opcode, made ? OURS.get(owner) : owner, mname, mdesc, itf);
                        }
                    };
                }
            }, 0);
            if (replaced[0] != OURS.size()) throw new IOException(args[0] + ": expected one each of " + OURS.keySet() + " in Dex2Asm, found " + replaced[0]);
            Files.write(file, writer.toByteArray());
        } catch (IOException e) {
            throw new UncheckedIOException(e);
        }
        System.out.println("arrays and boxed numbers stay before loops in " + args[0]);
    }
}
