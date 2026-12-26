package com.axrb.converter;

import com.googlecode.dex2jar.ir.expr.Value;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.BitSet;
import java.util.Collection;
import java.util.HashMap;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.AbstractInsnNode;
import org.objectweb.asm.tree.IincInsnNode;
import org.objectweb.asm.tree.InsnNode;
import org.objectweb.asm.tree.JumpInsnNode;
import org.objectweb.asm.tree.LabelNode;
import org.objectweb.asm.tree.LdcInsnNode;
import org.objectweb.asm.tree.LookupSwitchInsnNode;
import org.objectweb.asm.tree.MethodNode;
import org.objectweb.asm.tree.TableSwitchInsnNode;
import org.objectweb.asm.tree.TryCatchBlockNode;
import org.objectweb.asm.tree.VarInsnNode;
import org.objectweb.asm.tree.analysis.Analyzer;
import org.objectweb.asm.tree.analysis.AnalyzerException;
import org.objectweb.asm.tree.analysis.BasicVerifier;

/**
 * Makes HotSpot compile methods that hold a lock. It leaves such a method to its
 * interpreter for good, 10 to 400 times slower, unless it can prove that the lock is
 * released whatever happens. dex2jar's output often keeps it from doing so:
 *
 * - dex2jar takes array accesses and % for instructions that cannot throw, and leaves them
 *   out of the exception table. An app that catches their exceptions does not get them
 *   either. dex2jarErrors() corrects that before the conversion, for all methods.
 * - It loads a class that serves as a lock (a static synchronized method) once to enter and
 *   again to leave, which HotSpot does not take for the same object: lockLocals().
 * - It leaves constants out of the exception table. HotSpot counts loading one among the
 *   instructions that can throw: closeGaps().
 *
 * The last two do not change what the code does. A method that they cannot handle stays as
 * dex2jar made it. AXRB_DIRECT_DEX_LOCKS=0 leaves out all three.
 */
final class LockedMethods extends ClassVisitor {
    /** Without these changes. container_tool.cpp converts an app again when it is switched. */
    private static final boolean OFF = "0".equals(System.getenv("AXRB_DIRECT_DEX_LOCKS"));

    private final Set<String> methods;  // those that hold locks (name and descriptor)
    private String owner;
    private boolean changed;

    private LockedMethods(ClassVisitor next, Set<String> methods) {
        super(Opcodes.ASM9, next);
        this.methods = methods;
    }

    // ---- What dex2jar believes ----------------------------------------------------------------

    /**
     * Tells dex2jar that array accesses and % can throw. It moves an expression that
     * cannot to the place where its value is used, which may be outside the app's try block,
     * so % must stay where it is, as / does. Fails for another version of dex2jar than the
     * one that build.py names, and with it the framework's build.
     */
    static void dex2jarErrors() throws ReflectiveOperationException {
        if (OFF) return;
        final Class<?> aggregation = Class.forName("com.googlecode.dex2jar.ir.ts.AggTransformer");
        final Field flags = Value.VT.class.getDeclaredField("flags");
        flags.setAccessible(true);
        flags.setInt(Value.VT.ARRAY, flags.getInt(Value.VT.IDIV));
        flags.setInt(Value.VT.REM, flags.getInt(Value.VT.IDIV));
        // The table of the switch in isLocationInsensitive().
        final Field cases = Class.forName(aggregation.getName() + "$2").getDeclaredField("$SwitchMap$" + Value.VT.class.getName().replace('.', '$'));
        cases.setAccessible(true);
        final int[] table = (int[]) cases.get(null);
        table[Value.VT.REM.ordinal()] = table[Value.VT.IDIV.ordinal()];
        final Method moves = aggregation.getDeclaredMethod("isLocationInsensitive", Value.VT.class);
        moves.setAccessible(true);
        if (!Value.VT.ARRAY.canThrow() || !Value.VT.REM.canThrow() || (boolean) moves.invoke(null, Value.VT.REM) || !(boolean) moves.invoke(null, Value.VT.ADD))
            throw new IllegalStateException("dex2jar is not the version that LockedMethods knows");
    }

    // ---- Class files --------------------------------------------------------------------------

    /** The superclass of each class. */
    static Map<String, String> parents(Collection<byte[]> classes) {
        final Map<String, String> parents = new HashMap<>();
        for (byte[] bytes : classes) {
            final ClassReader reader = new ClassReader(bytes);
            if (reader.getSuperName() != null) parents.put(reader.getClassName(), reader.getSuperName());
        }
        return parents;
    }

    /** The class with its locks as HotSpot wants them, or the same array if there is nothing to change. */
    static byte[] fix(byte[] bytes, Map<String, String> parents) {
        if (OFF) return bytes;
        final ClassReader reader = new ClassReader(bytes);
        final Set<String> methods = new HashSet<>();
        reader.accept(new ClassVisitor(Opcodes.ASM9) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                return new MethodVisitor(Opcodes.ASM9) {
                    @Override
                    public void visitInsn(int opcode) {
                        if (opcode == Opcodes.MONITORENTER) methods.add(name + desc);
                    }
                };
            }
        }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
        if (methods.isEmpty()) return bytes;
        final ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_FRAMES) {
            @Override
            protected String getCommonSuperClass(String a, String b) {  // as dex2jar does it
                if (a.equals(b)) return a;
                final Set<String> above = new HashSet<>(Set.of(a));
                while (parents.containsKey(a)) above.add(a = parents.get(a));
                while (parents.containsKey(b)) {
                    b = parents.get(b);
                    if (above.contains(b)) return b;
                }
                try {
                    return super.getCommonSuperClass(a, b);
                } catch (Throwable notInTheJdk) {
                    return "java/lang/Object";
                }
            }
        };
        try {
            final LockedMethods visitor = new LockedMethods(writer, methods);
            reader.accept(visitor, 0);
            return visitor.changed ? writer.toByteArray() : bytes;
        } catch (RuntimeException e) {  // for example a method that dex2jar gave up in the middle
            System.err.printf("%s: its locks stay as dex2jar made them (%s)%n", reader.getClassName(), e);
            return bytes;
        }
    }

    @Override
    public void visit(int version, int access, String name, String signature, String superName, String[] interfaces) {
        owner = name;
        super.visit(version, access, name, signature, superName, interfaces);
    }

    @Override
    public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
        final MethodVisitor next = super.visitMethod(access, name, desc, signature, exceptions);
        if (!methods.contains(name + desc)) return next;  // copied as it is
        return new MethodNode(Opcodes.ASM9, access, name, desc, signature, exceptions) {
            @Override
            public void visitEnd() {
                super.visitEnd();
                final MethodNode fixed = new MethodNode(Opcodes.ASM9, access, name, desc, signature, null);
                accept(fixed);
                if (LockedMethods.this.fix(fixed)) {
                    changed = true;
                    fixed.accept(next);
                } else {
                    accept(next);
                }
            }
        };
    }

    // ---- Methods ------------------------------------------------------------------------------

    /** Whether the method was changed, and the result is valid. */
    private boolean fix(MethodNode m) {
        if (!valid(m)) return false;  // Nothing could be said about the result.
        final boolean fixed = lockLocals(m);
        if (fixed && !valid(m)) return false;
        return closeGaps(m) || fixed;
    }

    private boolean valid(MethodNode m) {
        try {
            new Analyzer<>(new BasicVerifier()).analyze(owner, m);
            return true;
        } catch (AnalyzerException e) {
            return false;
        }
    }

    /**
     * Keeps a class that is locked in a local variable of its own, and unlocks that. Only
     * these places write it, always with the same class; valid() finds out whether it was
     * written before each place that reads it.
     */
    private static boolean lockLocals(MethodNode m) {
        final Map<Object, Integer> locals = new HashMap<>();
        for (AbstractInsnNode n : m.instructions.toArray()) {
            if (n.getOpcode() != Opcodes.MONITORENTER || !(n.getPrevious() instanceof LdcInsnNode lock)) continue;
            Integer local = locals.get(lock.cst);
            if (local == null) locals.put(lock.cst, local = m.maxLocals++);
            m.instructions.insertBefore(n, new InsnNode(Opcodes.DUP));
            m.instructions.insertBefore(n, new VarInsnNode(Opcodes.ASTORE, local));
        }
        if (locals.isEmpty()) return false;
        ++m.maxStack;
        for (AbstractInsnNode n : m.instructions.toArray())
            if (n.getOpcode() == Opcodes.MONITOREXIT && n.getPrevious() instanceof LdcInsnNode lock && locals.containsKey(lock.cst))
                m.instructions.set(lock, new VarInsnNode(Opcodes.ALOAD, locals.get(lock.cst)));
        return true;
    }

    /**
     * Covers instructions that cannot throw, among them a constant, by the handler of the
     * instructions before or behind them, or another one that is entered with the same locks.
     * It never runs because of them.
     */
    private boolean closeGaps(MethodNode m) {
        final Code code = new Code(m);
        if (!code.balanced) return false;
        final List<List<TryCatchBlockNode>> gaps = new ArrayList<>();  // each with the entries that would close it
        for (int from = 0, to; from < code.size(); from = Math.max(to, from + 1)) {
            boolean constant = false, resolved = false;
            for (to = from; to < code.size() && code.locks[to] != null && code.locks[to].before != null && code.locks[to] == code.locks[from] && code.handler[to] == null
                    && cannotThrow(code.at(to)); ++to) {
                if (!(code.at(to) instanceof LdcInsnNode load)) continue;
                constant = true;
                resolved |= !(load.cst instanceof Number || load.cst instanceof String);
            }
            if (!constant) continue;
            final LabelNode before = code.handler(from - 1, code.locks[from]), after = code.handler(to, code.locks[from]);
            // Finding a class can fail. Then the app's own handler has to run, which is known if both sides have the same one.
            if (resolved && before != null && after != null && before != after) continue;
            final Set<LabelNode> handlers = new LinkedHashSet<>();
            handlers.add(before);
            handlers.add(after);
            if (!resolved)
                for (TryCatchBlockNode t : m.tryCatchBlocks)
                    if (t.type == null && code.locks[code.index.get(t.handler)] == code.locks[from]) handlers.add(t.handler);
            handlers.remove(null);
            final List<TryCatchBlockNode> entries = new ArrayList<>();
            for (LabelNode handler : handlers)
                if (!code.writesWhatIsRead(from, to, handler)) entries.add(new TryCatchBlockNode(new LabelNode(), new LabelNode(), handler, null));
            if (entries.isEmpty()) continue;
            for (TryCatchBlockNode entry : entries) {
                m.instructions.insertBefore(code.at(from), entry.start);
                m.instructions.insert(code.at(to - 1), entry.end);
            }
            gaps.add(entries);
        }
        if (gaps.isEmpty()) return false;
        final List<TryCatchBlockNode> table = m.tryCatchBlocks;
        final int known = table.size();
        for (List<TryCatchBlockNode> entries : gaps) table.add(entries.get(0));
        if (valid(m)) return true;
        // One of them gives a handler less than it needs. Only the others, then.
        table.subList(known, table.size()).clear();
        for (List<TryCatchBlockNode> entries : gaps)
            for (TryCatchBlockNode entry : entries) {
                table.add(entry);
                if (valid(m)) break;
                table.remove(table.size() - 1);
            }
        return table.size() > known;
    }

    /** Loading a constant counts as such here: at worst its class is not found. */
    private static boolean cannotThrow(AbstractInsnNode n) {
        final int op = n.getOpcode();
        if (op == Opcodes.IDIV || op == Opcodes.LDIV || op == Opcodes.IREM || op == Opcodes.LREM) return false;
        return op <= Opcodes.ALOAD || op >= Opcodes.ISTORE && op <= Opcodes.ASTORE || op >= Opcodes.POP && op <= Opcodes.IF_ACMPNE || op == Opcodes.GOTO
                || op == Opcodes.TABLESWITCH || op == Opcodes.LOOKUPSWITCH || op == Opcodes.IFNULL || op == Opcodes.IFNONNULL;
    }

    /** The locks that are held: the last MONITORENTER, and those before it. The same locks are always the same object. */
    private static final class Locks {
        private final Locks before;  // null: none is held
        private final Map<Integer, Locks> more = new HashMap<>();

        private Locks(Locks before) {
            this.before = before;
        }

        Locks after(int index, int opcode) {
            if (opcode == Opcodes.MONITOREXIT) return before;
            return opcode == Opcodes.MONITORENTER ? more.computeIfAbsent(index, i -> new Locks(this)) : this;
        }
    }

    /** The instructions of a method without labels and the like, and what is true before each of them. */
    private static final class Code {
        private final List<AbstractInsnNode> list = new ArrayList<>();
        private final Map<AbstractInsnNode, Integer> index = new IdentityHashMap<>();  // a label has the index of the instruction behind it
        private final List<TryCatchBlockNode> tries;
        final LabelNode[] handler;  // the one for all exceptions
        final Locks[] locks;        // null: never reached
        boolean balanced = true;    // the same locks on every way

        Code(MethodNode m) {
            tries = m.tryCatchBlocks;
            for (AbstractInsnNode n : m.instructions) {
                index.put(n, list.size());
                if (n.getOpcode() >= 0) list.add(n);
            }
            handler = new LabelNode[size()];
            locks = new Locks[size()];
            for (TryCatchBlockNode t : m.tryCatchBlocks)
                for (int i = index.get(t.start); t.type == null && i < index.get(t.end); ++i)
                    if (handler[i] == null) handler[i] = t.handler;
            final Locks none = new Locks(null);
            final ArrayDeque<Map.Entry<Integer, Locks>> open = new ArrayDeque<>(List.of(Map.entry(0, none)));
            while (!open.isEmpty()) {
                final int i = open.peek().getKey();
                final Locks held = open.poll().getValue();
                if (i >= size() || locks[i] != null && locks[i] != held) {
                    balanced = false;
                    return;
                }
                if (locks[i] != null) continue;
                locks[i] = held;
                for (int next : handlers(i)) open.add(Map.entry(next, held));
                final Locks then = held.after(i, at(i).getOpcode());
                if (then == null) {
                    balanced = false;
                    return;
                }
                for (int next : next(i)) open.add(Map.entry(next, then));
            }
        }

        int size() {
            return list.size();
        }

        AbstractInsnNode at(int i) {
            return list.get(i);
        }

        /** The handler of instruction `i`, if it is entered with these locks. */
        LabelNode handler(int i, Locks held) {
            if (i < 0 || i >= size() || handler[i] == null) return null;
            return locks[index.get(handler[i])] == held ? handler[i] : null;
        }

        /** Where the handlers of instruction `i` begin, if it can throw. */
        private List<Integer> handlers(int i) {
            final List<Integer> handlers = new ArrayList<>();
            if (!cannotThrow(at(i)) || at(i) instanceof LdcInsnNode)
                for (TryCatchBlockNode t : tries) if (index.get(t.start) <= i && i < index.get(t.end)) handlers.add(index.get(t.handler));
            return handlers;
        }

        private List<Integer> next(int i) {
            final List<Integer> next = new ArrayList<>();
            final AbstractInsnNode n = at(i);
            final List<LabelNode> labels = new ArrayList<>();
            if (n instanceof JumpInsnNode j) labels.add(j.label);
            if (n instanceof TableSwitchInsnNode s) {
                labels.addAll(s.labels);
                labels.add(s.dflt);
            }
            if (n instanceof LookupSwitchInsnNode s) {
                labels.addAll(s.labels);
                labels.add(s.dflt);
            }
            for (LabelNode label : labels) next.add(index.get(label));
            final int op = n.getOpcode();
            if (op != Opcodes.GOTO && op != Opcodes.TABLESWITCH && op != Opcodes.LOOKUPSWITCH && op != Opcodes.ATHROW && !(op >= Opcodes.IRETURN && op <= Opcodes.RETURN)) next.add(i + 1);
            return next;
        }

        /** Whether one of the instructions writes a variable whose value is used behind the handler. */
        boolean writesWhatIsRead(int from, int to, LabelNode handler) {
            for (int i = from; i < to; ++i)
                if (writes(at(i)) >= 0 && reads(index.get(handler), writes(at(i)))) return true;
            return false;
        }

        private static int writes(AbstractInsnNode n) {
            if (n instanceof IincInsnNode i) return i.var;
            return n instanceof VarInsnNode v && v.getOpcode() >= Opcodes.ISTORE ? v.var : -1;
        }

        private boolean reads(int from, int local) {
            final BitSet seen = new BitSet();
            for (ArrayDeque<Integer> open = new ArrayDeque<>(List.of(from)); !open.isEmpty();) {
                final int i = open.poll();
                if (i >= size() || seen.get(i)) continue;
                seen.set(i);
                if (at(i) instanceof VarInsnNode v && v.getOpcode() <= Opcodes.ALOAD && v.var == local || at(i) instanceof IincInsnNode n && n.var == local) return true;
                if (writes(at(i)) == local) continue;
                open.addAll(next(i));
                open.addAll(handlers(i));
            }
            return false;
        }
    }
}
