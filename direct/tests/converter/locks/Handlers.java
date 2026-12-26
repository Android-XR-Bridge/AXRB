import com.googlecode.d2j.DexLabel;
import com.googlecode.d2j.node.DexClassNode;
import com.googlecode.d2j.node.DexCodeNode;
import com.googlecode.d2j.node.DexFileNode;
import com.googlecode.d2j.node.DexMethodNode;
import com.googlecode.d2j.node.TryCatchNode;
import com.googlecode.d2j.node.insn.BaseSwitchStmtNode;
import com.googlecode.d2j.node.insn.DexLabelStmtNode;
import com.googlecode.d2j.node.insn.DexStmtNode;
import com.googlecode.d2j.node.insn.FieldStmtNode;
import com.googlecode.d2j.node.insn.JumpStmtNode;
import com.googlecode.d2j.node.insn.MethodStmtNode;
import com.googlecode.d2j.node.insn.TypeStmtNode;
import com.googlecode.d2j.reader.DexFileReader;
import com.googlecode.d2j.reader.MultiDexFileReader;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Collection;
import java.util.HashMap;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.AbstractInsnNode;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.FieldInsnNode;
import org.objectweb.asm.tree.JumpInsnNode;
import org.objectweb.asm.tree.LookupSwitchInsnNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.objectweb.asm.tree.MethodNode;
import org.objectweb.asm.tree.TableSwitchInsnNode;
import org.objectweb.asm.tree.TryCatchBlockNode;
import org.objectweb.asm.tree.TypeInsnNode;

/**
 * Compares the exception handlers of converted code with the DEX file's. For every
 * instruction that can throw, the handlers have to be the same, in the same order.
 * The instructions of a method have other places after the conversion: one is known by what
 * it does ("call a/B.c"), and a handler by its exception and the first things it does.
 *
 * Methods in which dex2jar found a constant null or a division by 0 are only counted: it
 * writes "throw" for those, and leaves out what follows.
 *
 * usage: java -cp "lib/*" Handlers.java app.apk|classes.dex converted.jar
 */
public final class Handlers {
    /** What an instruction does, its handlers, and whether it can be reached. */
    private record Place(String what, String handlers, boolean reached) {}

    private static String name(String type) {  // dex2jar has no '-' in names
        return (type.startsWith("L") && type.endsWith(";") ? type.substring(1, type.length() - 1) : type).replace('-', '_');
    }

    /** null: cannot throw, or is not compared. */
    private static String call(String owner, String name) {
        if (name.equals("valueOf") && owner.startsWith("java/lang/")) return null;  // left out where nobody needs the object
        if (owner.equals("com/axrb/runtime/FileDescriptors")) return "call java/io/FileDescriptor." + name + "Int$";  // Main.java replaces these
        if (owner.equals("com/axrb/runtime/NativeLoader")) return "call java/lang/System." + name.replace("runtimeLoad", "load");
        return "call " + (owner.equals("java/lang/Runtime") && name.startsWith("load") ? "java/lang/System" : owner) + "." + name;
    }

    // ---- DEX ------------------------------------------------------------------------------------

    private static String what(DexStmtNode s) {
        if (s.op == null) return null;
        final String op = s.op.name();
        if (s instanceof MethodStmtNode m) return call(name(m.method.getOwner()), m.method.getName().replace('-', '_'));
        if (s instanceof FieldStmtNode f) return (op.contains("PUT") ? "put " : "get ") + name(f.field.getOwner()) + "." + f.field.getName().replace('-', '_');
        if (op.startsWith("AGET")) return "array load";
        if (op.startsWith("APUT")) return "array store";
        if (op.startsWith("REM_INT") || op.startsWith("REM_LONG")) return "%";
        if (op.startsWith("DIV_INT") || op.startsWith("DIV_LONG")) return "/";
        if (op.equals("CHECK_CAST")) return "cast " + name(((TypeStmtNode) s).type);
        if (op.equals("INSTANCE_OF")) return "instanceof " + name(((TypeStmtNode) s).type);
        return switch (op) {
            case "ARRAY_LENGTH" -> "length";
            case "THROW" -> "throw";
            case "MONITOR_ENTER" -> "enter";
            case "MONITOR_EXIT" -> "exit";
            default -> null;
        };
    }

    private static List<Place> places(DexCodeNode code) {
        final List<DexStmtNode> all = code.stmts;
        final List<TryCatchNode> tries = code.tryStmts == null ? List.of() : code.tryStmts;
        final Map<DexLabel, Integer> at = new HashMap<>();
        for (int i = 0; i < all.size(); ++i) if (all.get(i) instanceof DexLabelStmtNode l) at.put(l.label, i);

        // dex2jar leaves out what cannot be reached. It takes loading a constant for something that cannot throw.
        final boolean[] reached = new boolean[all.size() + 1];
        for (ArrayDeque<Integer> open = new ArrayDeque<>(List.of(0)); !open.isEmpty();) {
            final int i = open.poll();
            if (i >= all.size() || reached[i]) continue;
            reached[i] = true;
            final DexStmtNode s = all.get(i);
            if (s.op != null && s.op.canThrow() && !s.op.name().startsWith("CONST") && !(s instanceof MethodStmtNode && what(s) == null))
                for (TryCatchNode t : tries)
                    if (at.get(t.start) <= i && i < at.get(t.end)) for (DexLabel handler : t.handler) open.add(at.get(handler));
            if (s instanceof JumpStmtNode j) open.add(at.get(j.label));
            if (s instanceof BaseSwitchStmtNode w) for (DexLabel label : w.labels) open.add(at.get(label));
            if (s.op == null || s.op.canContinue()) open.add(i + 1);
        }

        final List<Place> places = new ArrayList<>();
        for (int i = 0; i < all.size(); ++i) {
            if (what(all.get(i)) == null) continue;
            final StringBuilder handlers = new StringBuilder();
            search:
            for (TryCatchNode t : tries) {
                if (i < at.get(t.start) || i >= at.get(t.end)) continue;
                for (int h = 0; h < t.handler.length; ++h) {
                    handlers.append(t.type[h] == null ? "*" : name(t.type[h])).append(" -> ").append(beginning(all, at, at.get(t.handler[h]))).append("; ");
                    if (t.type[h] == null) break search;  // the ones behind it get nothing
                }
            }
            places.add(new Place(what(all.get(i)), handlers.toString(), reached[i]));
        }
        return places;
    }

    private static String beginning(List<DexStmtNode> all, Map<DexLabel, Integer> at, int i) {
        final List<String> found = new ArrayList<>();
        for (int steps = 0; steps < 400 && i < all.size() && found.size() < 3; ++steps) {
            final DexStmtNode s = all.get(i);
            final String what = what(s);
            if (what != null && !what.equals("array store")) found.add(what);  // see main() about those
            if (s.op != null && s.op.name().startsWith("GOTO")) {
                i = at.get(((JumpStmtNode) s).label);
                continue;
            }
            if (s.op != null && (s.op.canBranch() || s.op.canSwitch() || !s.op.canContinue())) break;
            ++i;
        }
        return String.join(", ", found);
    }

    // ---- JVM ------------------------------------------------------------------------------------

    private static String what(AbstractInsnNode n) {
        final int op = n.getOpcode();
        if (n instanceof MethodInsnNode m) return call(m.owner, m.name);
        if (n instanceof FieldInsnNode f) return (op == Opcodes.PUTFIELD || op == Opcodes.PUTSTATIC ? "put " : "get ") + f.owner + "." + f.name;
        if (op >= Opcodes.IALOAD && op <= Opcodes.SALOAD) return "array load";
        if (op >= Opcodes.IASTORE && op <= Opcodes.SASTORE) return "array store";
        return switch (op) {
            case Opcodes.IREM, Opcodes.LREM -> "%";
            case Opcodes.IDIV, Opcodes.LDIV -> "/";
            case Opcodes.CHECKCAST -> "cast " + ((TypeInsnNode) n).desc;
            case Opcodes.INSTANCEOF -> "instanceof " + ((TypeInsnNode) n).desc;
            case Opcodes.ARRAYLENGTH -> "length";
            case Opcodes.ATHROW -> "throw";
            case Opcodes.MONITORENTER -> "enter";
            case Opcodes.MONITOREXIT -> "exit";
            default -> null;
        };
    }

    private static List<Place> places(MethodNode method) {
        final AbstractInsnNode[] all = method.instructions.toArray();
        final Map<AbstractInsnNode, Integer> at = new IdentityHashMap<>();
        for (int i = 0; i < all.length; ++i) at.put(all[i], i);
        final List<Place> places = new ArrayList<>();
        for (int i = 0; i < all.length; ++i) {
            if (what(all[i]) == null) continue;
            final StringBuilder handlers = new StringBuilder();
            for (TryCatchBlockNode t : method.tryCatchBlocks) {
                if (i < at.get(t.start) || i >= at.get(t.end)) continue;
                handlers.append(t.type == null ? "*" : t.type).append(" -> ").append(beginning(all, at, at.get(t.handler))).append("; ");
                if (t.type == null) break;
            }
            places.add(new Place(what(all[i]), handlers.toString(), true));
        }
        return places;
    }

    private static String beginning(AbstractInsnNode[] all, Map<AbstractInsnNode, Integer> at, int i) {
        final List<String> found = new ArrayList<>();
        for (int steps = 0; steps < 800 && i < all.length && found.size() < 3; ++steps) {
            final AbstractInsnNode n = all[i];
            final int op = n.getOpcode();
            final String what = what(n);
            if (what != null && !what.equals("array store")) found.add(what);  // see main() about those
            if (op == Opcodes.GOTO) {
                i = at.get(((JumpInsnNode) n).label);
                continue;
            }
            if (n instanceof JumpInsnNode || n instanceof TableSwitchInsnNode || n instanceof LookupSwitchInsnNode || op == Opcodes.ATHROW
                    || op >= Opcodes.IRETURN && op <= Opcodes.RETURN) break;
            ++i;
        }
        return String.join(", ", found);
    }

    // ---- Comparison -------------------------------------------------------------------------------

    private static Map<String, List<String>> handlers(List<Place> places, boolean reached) {
        final Map<String, List<String>> handlers = new HashMap<>();
        for (Place p : places) if (p.reached == reached) handlers.computeIfAbsent(p.what, k -> new ArrayList<>()).add(p.handlers);
        return handlers;
    }

    /** What is in `a` and not in `b`. If there is another number of them (dex2jar doubles some code and leaves some out), only what `b` has nowhere. */
    private static List<String> without(List<String> a, List<String> b) {
        final List<String> rest = new ArrayList<>(a);
        if (a.size() != b.size()) rest.removeAll(new HashSet<>(b));
        else for (String s : b) rest.remove(s);
        return rest;
    }

    private static int count(Map<String, List<String>> handlers, String exception) {
        return handlers.getOrDefault("call java/lang/" + exception + ".<init>", List.of()).size();
    }

    public static void main(String[] args) throws Exception {
        final Path app = Path.of(args[0]);
        final Collection<byte[]> dexes = new ArrayList<>();
        if (app.toString().endsWith(".dex")) dexes.add(Files.readAllBytes(app));
        else try (ZipFile zip = new ZipFile(app.toFile())) {
            for (int i = 1; zip.getEntry("classes" + (i > 1 ? i : "") + ".dex") instanceof ZipEntry e; ++i) dexes.add(zip.getInputStream(e).readAllBytes());
        }
        int methods = 0, constant = 0, different = 0;
        final Set<String> done = new HashSet<>();
        try (ZipFile jar = new ZipFile(args[1])) {
            for (byte[] dex : dexes) {
                final DexFileNode file = new DexFileNode();
                MultiDexFileReader.open(dex).accept(file, DexFileReader.SKIP_DEBUG | DexFileReader.IGNORE_READ_EXCEPTION);
                for (DexClassNode c : file.clzs) {
                    final ZipEntry entry = jar.getEntry(name(c.className) + ".class");
                    if (entry == null || c.methods == null || !done.add(c.className)) continue;
                    final ClassNode converted = new ClassNode();
                    new ClassReader(jar.getInputStream(entry)).accept(converted, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
                    final Map<String, MethodNode> by = new HashMap<>();
                    for (MethodNode m : converted.methods) by.put(m.name + m.desc, m);
                    for (DexMethodNode m : c.methods) {
                        final MethodNode now = by.get((m.method.getName() + m.method.getDesc()).replace('-', '_'));
                        if (m.codeNode == null || now == null) continue;
                        if ((m.codeNode.tryStmts == null || m.codeNode.tryStmts.isEmpty()) && now.tryCatchBlocks.isEmpty()) continue;
                        ++methods;
                        final List<Place> places = places(m.codeNode);
                        final Map<String, List<String>> before = handlers(places, true), dead = handlers(places, false), after = handlers(places(now), true);
                        if (count(after, "NullPointerException") > count(before, "NullPointerException")
                                || count(after, "ArithmeticException") > count(before, "ArithmeticException")
                                || count(after, "NegativeArraySizeException") > count(before, "NegativeArraySizeException")) {
                            ++constant;
                            continue;
                        }
                        // dex2jar writes an array with its values as one store for each.
                        final boolean filled = m.codeNode.stmts.stream().anyMatch(s -> s.op != null && s.op.name().startsWith("FILL"));
                        boolean same = true;
                        final Set<String> kinds = new TreeSet<>(before.keySet());
                        kinds.addAll(after.keySet());
                        for (String kind : kinds) {
                            final List<String> a = before.getOrDefault(kind, List.of()), b = after.getOrDefault(kind, List.of());
                            final List<String> lost = without(a, b), extra = without(b, a);
                            if (a.size() != b.size()) extra.removeAll(dead.getOrDefault(kind, List.of()));
                            if (filled && kind.equals("array store")) extra.clear();
                            for (String s : lost) System.out.println("LOST  " + name(c.className) + "." + now.name + now.desc + " " + kind + " {" + s + "}");
                            for (String s : extra) System.out.println("EXTRA " + name(c.className) + "." + now.name + now.desc + " " + kind + " {" + s + "}");
                            same &= lost.isEmpty() && extra.isEmpty();
                        }
                        if (!same) ++different;
                    }
                }
            }
        }
        System.out.printf("%d methods with handlers, %d differ, %d with a constant null or 0%n", methods, different, constant);
    }
}
