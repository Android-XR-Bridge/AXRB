package com.axrb.converter;

import com.googlecode.d2j.DexLabel;
import com.googlecode.d2j.Method;
import com.googlecode.d2j.node.DexClassNode;
import com.googlecode.d2j.node.DexCodeNode;
import com.googlecode.d2j.node.DexFileNode;
import com.googlecode.d2j.node.DexMethodNode;
import com.googlecode.d2j.node.TryCatchNode;
import com.googlecode.d2j.node.insn.BaseSwitchStmtNode;
import com.googlecode.d2j.node.insn.DexLabelStmtNode;
import com.googlecode.d2j.node.insn.DexStmtNode;
import com.googlecode.d2j.node.insn.JumpStmtNode;
import com.googlecode.d2j.node.insn.MethodStmtNode;
import com.googlecode.d2j.node.insn.Stmt2RNode;
import com.googlecode.d2j.node.insn.TypeStmtNode;
import com.googlecode.d2j.reader.BaseDexFileReader;
import com.googlecode.d2j.reader.Op;
import com.googlecode.d2j.visitors.DexFileVisitor;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * Objects that are created with a constructor of a superclass. R8 removes a constructor
 * that only calls the superclass's, and the code that creates a T then reads
 *
 *     new-instance T, invoke-direct S.&lt;init&gt;
 *
 * ART creates a T and runs the constructor of S on it. dex2jar makes "new S" of it, the
 * wrong class or one that is abstract. A class file can say the same as the DEX code:
 *
 *     new T, invokespecial S.&lt;init&gt;
 *
 * as the JDK's own code for deserialization does. Only a verifier objects, and app code
 * runs without one (jvm.cpp). T gets no constructor, so reflection finds what it finds on
 * Android.
 *
 * dex2jar knows one class for both, so it gets the name "T\1S" for it (mark()), and
 * restore() puts the two back into its class file.
 */
final class Constructors {
    /** Between the class and the constructor's: a character that no name in a DEX file has. */
    private static final char BOTH = '\1';

    private Constructors() {}

    /** The reader, with the constructor calls marked in what it reads. */
    static BaseDexFileReader marked(BaseDexFileReader reader) {
        return new BaseDexFileReader() {
            @Override
            public int getDexVersion() {
                return reader.getDexVersion();
            }

            @Override
            public List<String> getClassNames() {
                return reader.getClassNames();
            }

            @Override
            public void accept(DexFileVisitor visitor) {
                reader.accept(visitor);
                mark(visitor);
            }

            @Override
            public void accept(DexFileVisitor visitor, int config) {
                reader.accept(visitor, config);
                mark(visitor);
            }

            @Override
            public void accept(DexFileVisitor visitor, int index, int config) {
                reader.accept(visitor, index, config);
                mark(visitor);
            }
        };
    }

    private static void mark(DexFileVisitor visitor) {
        for (DexClassNode c : ((DexFileNode) visitor).clzs) mark(c);
    }

    static void mark(DexClassNode c) {
        if (c.methods == null) return;
        for (DexMethodNode m : c.methods)
            if (m.codeNode != null && m.codeNode.stmts.stream().anyMatch(s -> s.op == Op.NEW_INSTANCE)) mark(m.codeNode);
    }

    /**
     * Follows the new objects through the registers. A verifier makes sure that a
     * constructor is only called on an object from one place (or on "this"), so other
     * writes to a register do not matter.
     */
    private static void mark(DexCodeNode code) {
        final List<DexStmtNode> list = code.stmts;
        final Map<DexLabel, Integer> labels = new IdentityHashMap<>();
        for (int i = 0; i < list.size(); ++i)
            if (list.get(i) instanceof DexLabelStmtNode s) labels.put(s.label, i);
        final List<List<Integer>> handlers = new ArrayList<>();  // of each instruction
        for (int i = 0; i < list.size(); ++i) handlers.add(List.of());
        for (TryCatchNode t : code.tryStmts == null ? List.<TryCatchNode>of() : code.tryStmts)
            for (int i = labels.get(t.start); i < labels.get(t.end); ++i) {
                final List<Integer> all = new ArrayList<>(handlers.get(i));
                for (DexLabel handler : t.handler) all.add(labels.get(handler));
                handlers.set(i, all);
            }

        final Map<Integer, String> created = new HashMap<>();  // constructor call -> the class of its object
        final Map<Integer, Map<Integer, TypeStmtNode>> before = new HashMap<>();  // at a label: register -> new-instance
        final ArrayDeque<Integer> open = new ArrayDeque<>();
        final Flow flow = (to, objects) -> {
            final Map<Integer, TypeStmtNode> known = before.get(to);
            if (known == null) before.put(to, new HashMap<>(objects));
            else if (!known.entrySet().retainAll(objects.entrySet())) return;
            open.add(to);
        };
        flow.reach(0, Map.of());
        while (!open.isEmpty()) {
            final int from = open.poll();
            final Map<Integer, TypeStmtNode> objects = new HashMap<>(before.get(from));
            for (int i = from; i < list.size(); ++i) {
                final DexStmtNode s = list.get(i);
                if (i != from && s instanceof DexLabelStmtNode) {
                    flow.reach(i, objects);
                    break;
                }
                for (int handler : handlers.get(i)) flow.reach(handler, objects);
                if (s instanceof TypeStmtNode t && t.op == Op.NEW_INSTANCE) {
                    objects.put(t.a, t);
                } else if (s instanceof Stmt2RNode move && (s.op == Op.MOVE_OBJECT || s.op == Op.MOVE_OBJECT_FROM16 || s.op == Op.MOVE_OBJECT_16)) {
                    if (objects.containsKey(move.b)) objects.put(move.a, objects.get(move.b));
                    else objects.remove(move.a);
                } else if (s instanceof MethodStmtNode call && call.method.getName().equals("<init>")) {
                    final TypeStmtNode object = objects.remove(call.args[0]);
                    created.put(i, object == null ? null : object.type);
                } else if (s instanceof JumpStmtNode jump) {
                    flow.reach(labels.get(jump.label), objects);
                } else if (s instanceof BaseSwitchStmtNode jump) {
                    for (DexLabel label : jump.labels) flow.reach(labels.get(label), objects);
                }
                if (s.op != null && !s.op.canContinue()) break;
            }
        }
        created.forEach((i, type) -> {
            final MethodStmtNode call = (MethodStmtNode) list.get(i);
            final String owner = call.method.getOwner();
            if (type == null || type.equals(owner)) return;
            final String both = type.substring(0, type.length() - 1) + BOTH + owner.substring(1);
            list.set(i, new MethodStmtNode(call.op, call.args, new Method(both, "<init>", call.method.getProto())));
        });
    }

    private interface Flow {
        void reach(int to, Map<Integer, TypeStmtNode> objects);
    }

    // ---- Class files --------------------------------------------------------------------------

    /** The class with both names where they belong, or the same array if it has no marked calls. */
    static byte[] restore(byte[] bytes) {
        final ClassReader reader = new ClassReader(bytes);
        if (!marked(reader)) return bytes;
        final ClassWriter writer = new ClassWriter(0);
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                return new MethodVisitor(Opcodes.ASM9, super.visitMethod(access, name, desc, signature, exceptions)) {
                    @Override
                    public void visitTypeInsn(int opcode, String type) {
                        super.visitTypeInsn(opcode, object(type));
                    }

                    @Override
                    public void visitMethodInsn(int opcode, String owner, String mname, String mdesc, boolean itf) {
                        super.visitMethodInsn(opcode, owner.substring(owner.indexOf(BOTH) + 1), mname, mdesc, itf);
                    }

                    @Override
                    public void visitFrame(int type, int locals, Object[] local, int stacks, Object[] stack) {
                        super.visitFrame(type, locals, objects(local, locals), stacks, objects(stack, stacks));
                    }
                };
            }
        }, 0);
        return writer.toByteArray();
    }

    private static boolean marked(ClassReader reader) {
        final char[] text = new char[reader.getMaxStringLength()];
        for (int i = 1; i < reader.getItemCount(); ++i) {
            final int item = reader.getItem(i);
            if (item > 0 && reader.readByte(item - 1) == 7 /* CONSTANT_Class */ && reader.readUTF8(item, text).indexOf(BOTH) >= 0) return true;
        }
        return false;
    }

    private static String object(String type) {
        final int end = type.indexOf(BOTH);
        return end < 0 ? type : type.substring(0, end);
    }

    private static Object[] objects(Object[] types, int count) {
        final Object[] all = types == null ? null : types.clone();
        for (int i = 0; i < count && all != null; ++i)
            if (all[i] instanceof String type) all[i] = object(type);
        return all;
    }
}
