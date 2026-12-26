import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.FieldNode;
import org.objectweb.asm.tree.MethodNode;

/**
 * Completes the framework with the rest of Android's public API: every public
 * or protected class, method and field the SDK's android.jar declares and the
 * compiled framework lacks. What it adds does nothing and returns an empty
 * value (com.axrb.runtime.ApiStub reports its first use), so an app that refers
 * to it still loads and runs. Nothing the framework has is changed.
 *
 *   java -cp "third_party/dex2jar/.../lib/*" ApiStubs.java android.jar classes-directory
 *
 * Returned values: 0 and false; empty arrays and collections; the object itself
 * from a builder's methods; a new object from build(), create...() and
 * obtain(), if its class is generated too; otherwise null.
 */
public final class ApiStubs {
    static final String[] PACKAGES = {"android/", "dalvik/", "org/json/", "org/xmlpull/", "javax/microedition/"};
    static final String MARKER = "com/axrb/runtime/ApiStub";
    static final String MARKED = "(L" + MARKER + ";)V";

    static final Map<String, ClassNode> api = new TreeMap<>();
    static final Map<String, ClassNode> ours = new HashMap<>();
    static final Map<String, ClassNode> platform = new HashMap<>();  // the JDK's

    public static void main(String[] args) throws IOException {
        try (ZipFile jar = new ZipFile(args[0])) {
            for (ZipEntry e : Collections.list(jar.entries())) {
                if (!e.getName().endsWith(".class") || !wanted(e.getName()) || e.getName().endsWith("package-info.class")) continue;
                try (InputStream in = jar.getInputStream(e)) {
                    final ClassNode c = read(in, ClassReader.SKIP_CODE);
                    if (visible(c.access) && visibleOuters(c)) api.put(c.name, c);
                }
            }
        }
        final Path out = Path.of(args[1]);
        final List<Path> files;
        try (Stream<Path> all = Files.walk(out)) {
            files = all.filter(p -> p.toString().endsWith(".class")).toList();
        }
        for (Path p : files) {
            try (InputStream in = Files.newInputStream(p)) {
                final ClassNode c = read(in, 0);
                ours.put(c.name, c);
            }
        }
        // Classes that are missing altogether, then members of those that are not.
        int classes = 0;
        int members = 0;
        final Map<String, ClassNode> made = new LinkedHashMap<>();
        for (ClassNode c : api.values())
            if (!ours.containsKey(c.name)) made.put(c.name, c);
        final List<ClassNode> changed = new ArrayList<>();
        for (ClassNode c : api.values()) {
            if (made.containsKey(c.name)) continue;
            final int added = complete(ours.get(c.name), c, made);
            members += added;
            if (added > 0) changed.add(ours.get(c.name));
        }
        for (ClassNode c : made.values()) {
            changed.add(generate(c, made));
            classes++;
        }
        for (ClassNode c : changed) {
            final ClassWriter w = new ClassWriter(ClassWriter.COMPUTE_MAXS);
            c.accept(w);
            final Path p = out.resolve(c.name + ".class");
            Files.createDirectories(p.getParent());
            Files.write(p, w.toByteArray());
        }
        System.out.println("completed the public API: " + classes + " classes, " + members + " members of others");
    }

    static boolean wanted(String name) {
        for (String p : PACKAGES) if (name.startsWith(p)) return true;
        return false;
    }

    static boolean visible(int access) {
        return (access & (Opcodes.ACC_PUBLIC | Opcodes.ACC_PROTECTED)) != 0;
    }

    static boolean visibleOuters(ClassNode c) {
        for (var i : c.innerClasses) if (i.name.equals(c.name) && !visible(i.access)) return false;
        return true;
    }

    static ClassNode read(InputStream in, int options) throws IOException {
        final ClassNode c = new ClassNode();
        new ClassReader(in).accept(c, options);
        return c;
    }

    /** A class as it will be: ours, a generated one, or the JDK's. */
    static ClassNode find(String name) {
        if (name == null) return null;
        if (ours.containsKey(name)) return ours.get(name);
        if (api.containsKey(name)) return api.get(name);
        return platform.computeIfAbsent(name, n -> {
            try (InputStream in = ClassLoader.getSystemResourceAsStream(n + ".class")) {
                return in == null ? null : read(in, ClassReader.SKIP_CODE);
            } catch (IOException e) {
                return null;
            }
        });
    }

    static String parameters(String descriptor) {
        return descriptor.substring(0, descriptor.indexOf(')') + 1);
    }

    /** The method the JVM would find from `c`: with the same parameters, and the same return type if `exact`. */
    static MethodNode resolve(ClassNode c, String name, String descriptor, boolean exact, ClassNode[] owner) {
        if (c == null) return null;
        for (MethodNode m : c.methods) {
            if (!m.name.equals(name) || !visible(m.access)) continue;
            if (exact ? m.desc.equals(descriptor) : parameters(m.desc).equals(parameters(descriptor))) {
                owner[0] = c;
                return m;
            }
        }
        final MethodNode up = resolve(find(c.superName), name, descriptor, exact, owner);
        if (up != null) return up;
        for (String i : c.interfaces) {
            final MethodNode m = resolve(find(i), name, descriptor, exact, owner);
            if (m != null) return m;
        }
        return null;
    }

    static boolean hasField(ClassNode c, String name) {
        if (c == null) return false;
        for (FieldNode f : c.fields) if (f.name.equals(name)) return true;
        if (hasField(find(c.superName), name)) return true;
        for (String i : c.interfaces) if (hasField(find(i), name)) return true;
        return false;
    }

    static boolean isA(String name, String wanted) {
        for (ClassNode c = find(name); c != null; c = find(c.superName)) {
            if (c.name.equals(wanted)) return true;
            for (String i : c.interfaces) if (isA(i, wanted)) return true;
        }
        return false;
    }

    static int complete(ClassNode mine, ClassNode full, Map<String, ClassNode> made) {
        int added = 0;
        final boolean isInterface = (mine.access & Opcodes.ACC_INTERFACE) != 0;
        final boolean isAbstract = (mine.access & Opcodes.ACC_ABSTRACT) != 0;
        if ((mine.access & (Opcodes.ACC_ENUM | Opcodes.ACC_ANNOTATION)) != 0) return 0;
        for (String i : full.interfaces) {
            if (isA(mine.name, i) || find(i) == null) continue;
            // Its methods come below: Android's class declares or inherits them.
            mine.interfaces.add(i);
            added++;
        }
        for (FieldNode f : full.fields) {
            if (!visible(f.access) || hasField(mine, f.name)) continue;
            mine.fields.add(new FieldNode(f.access, f.name, f.desc, f.signature, f.value));
            added++;
        }
        if (!isInterface) pair(mine, full.methods.stream().filter(m -> visible(m.access) && resolve(mine, m.name, m.desc, false, new ClassNode[1]) == null).toList());
        for (MethodNode m : full.methods) {
            if (!visible(m.access) || m.name.equals("<clinit>")) continue;
            final ClassNode[] owner = {null};
            final boolean constructor = m.name.equals("<init>");
            if (constructor) {
                if (mine.methods.stream().anyMatch(x -> x.name.equals("<init>") && x.desc.equals(m.desc))) continue;
            } else if (mine.methods.stream().anyMatch(x -> x.name.equals(m.name) && x.desc.equals(m.desc))
                    || resolve(mine, m.name, m.desc, true, owner) != null && !lacksBody(mine, m)) {
                continue;
            }
            final MethodNode stub = new MethodNode(m.access & ~(Opcodes.ACC_ABSTRACT | Opcodes.ACC_FINAL | Opcodes.ACC_NATIVE | Opcodes.ACC_SYNCHRONIZED),
                    m.name, m.desc, m.signature, m.exceptions.toArray(new String[0]));
            // The same method under another return type (a covariant one): call it, unless nothing would answer.
            final MethodNode same = constructor ? null : resolve(mine, m.name, m.desc, false, owner);
            if (same != null && !same.desc.equals(m.desc) && (isAbstract || (same.access & Opcodes.ACC_ABSTRACT) == 0) && (same.access & Opcodes.ACC_STATIC) == (m.access & Opcodes.ACC_STATIC)
                    && Type.getReturnType(m.desc).getSort() >= Type.ARRAY && Type.getReturnType(same.desc).getSort() >= Type.ARRAY) {
                forward(stub, owner[0], same);
            } else if (constructor) {
                if (isInterface || !construct(stub, mine.superName, mine.name + ".<init>" + m.desc)) continue;
            } else {
                body(stub, mine.name, made);
            }
            mine.methods.add(stub);
            added++;
        }
        return added;
    }

    /**
     * Android's class answers `m`, and ours has it only as an interface's (or an
     * abstract class's) method without a body: calling it would be an error.
     */
    static boolean lacksBody(ClassNode mine, MethodNode m) {
        final boolean isAbstract = (mine.access & (Opcodes.ACC_ABSTRACT | Opcodes.ACC_INTERFACE)) != 0;
        if (isAbstract && (m.access & Opcodes.ACC_ABSTRACT) != 0) return false;
        for (ClassNode c = mine; c != null; c = find(c.superName)) {
            for (MethodNode x : c.methods) {
                if (x.name.equals(m.name) && x.desc.equals(m.desc) && visible(x.access)) return (x.access & Opcodes.ACC_ABSTRACT) != 0;
            }
        }
        return !hasDefault(mine, m);
    }

    /** An interface of the class or of those above it has a body for the method. */
    static boolean hasDefault(ClassNode c, MethodNode m) {
        if (c == null) return false;
        for (String name : c.interfaces) {
            final ClassNode i = find(name);
            if (i != null && i.methods.stream().anyMatch(x -> x.name.equals(m.name) && x.desc.equals(m.desc) && (x.access & (Opcodes.ACC_ABSTRACT | Opcodes.ACC_STATIC)) == 0)) return true;
            if (hasDefault(i, m)) return true;
        }
        return hasDefault(find(c.superName), m);
    }

    static ClassNode generate(ClassNode full, Map<String, ClassNode> made) {
        final boolean isInterface = (full.access & Opcodes.ACC_INTERFACE) != 0;
        final boolean isEnum = (full.access & Opcodes.ACC_ENUM) != 0;
        final ClassNode c = new ClassNode();
        c.visit(Opcodes.V17, full.access & ~Opcodes.ACC_FINAL, full.name, full.signature, full.superName, full.interfaces.toArray(new String[0]));
        c.innerClasses.addAll(full.innerClasses);
        c.nestHostClass = null;
        for (FieldNode f : full.fields)
            if (visible(f.access)) c.fields.add(new FieldNode(isInterface || f.value != null || isEnum ? f.access : f.access & ~Opcodes.ACC_FINAL, f.name, f.desc, f.signature, f.value));
        if (isEnum) {
            enumeration(c, full);
        }
        if (!isInterface) pair(c, full.methods.stream().filter(m -> visible(m.access) && (m.access & Opcodes.ACC_ABSTRACT) == 0).toList());
        for (MethodNode m : full.methods) {
            if (!visible(m.access) || m.name.equals("<clinit>")) continue;
            if (isEnum && (m.name.equals("<init>") || m.name.equals("values") || m.name.equals("valueOf"))) continue;
            final boolean isAbstract = (m.access & Opcodes.ACC_ABSTRACT) != 0;
            if (!isInterface && isObjects(m)) continue;  // also where Android's class makes its subclasses write them
            final MethodNode stub = new MethodNode(m.access & ~(Opcodes.ACC_FINAL | Opcodes.ACC_NATIVE | Opcodes.ACC_SYNCHRONIZED), m.name, m.desc,
                    m.signature, m.exceptions.toArray(new String[0]));
            stub.annotationDefault = m.annotationDefault;
            if (!isAbstract) {
                if (m.name.equals("<init>")) {
                    if (!construct(stub, c.superName, c.name + ".<init>" + m.desc)) continue;
                } else {
                    final ClassNode[] owner = {null};
                    // What a class of ours above it does is better than nothing.
                    final MethodNode above = (m.access & Opcodes.ACC_STATIC) != 0 ? null : resolve(find(c.superName), m.name, m.desc, true, owner);
                    if (above != null && (above.access & Opcodes.ACC_ABSTRACT) == 0 && !made.containsKey(owner[0].name)) continue;
                    body(stub, c.name, made);
                }
            }
            c.methods.add(stub);
        }
        if (!isInterface && !isEnum) {
            final MethodNode marked = new MethodNode(Opcodes.ACC_PUBLIC | Opcodes.ACC_SYNTHETIC, "<init>", MARKED, null, null);
            if (construct(marked, c.superName, null)) c.methods.add(marked);
        }
        return c;
    }

    /** One that java.lang.Object answers well enough. */
    static boolean isObjects(MethodNode m) {
        return m.name.equals("toString") && m.desc.equals("()Ljava/lang/String;") || m.name.equals("hashCode") && m.desc.equals("()I")
                || m.name.equals("equals") && m.desc.equals("(Ljava/lang/Object;)Z");
    }

    static void enumeration(ClassNode c, ClassNode full) {
        final List<FieldNode> constants = full.fields.stream().filter(f -> (f.access & Opcodes.ACC_ENUM) != 0).toList();
        final String self = "L" + c.name + ";";
        c.access |= Opcodes.ACC_FINAL;
        c.access &= ~Opcodes.ACC_ABSTRACT;
        c.fields.add(new FieldNode(Opcodes.ACC_PRIVATE | Opcodes.ACC_STATIC | Opcodes.ACC_FINAL | Opcodes.ACC_SYNTHETIC, "$VALUES", "[" + self, null, null));
        final MethodNode init = new MethodNode(Opcodes.ACC_PRIVATE, "<init>", "(Ljava/lang/String;I)V", null, null);
        init.visitVarInsn(Opcodes.ALOAD, 0);
        init.visitVarInsn(Opcodes.ALOAD, 1);
        init.visitVarInsn(Opcodes.ILOAD, 2);
        init.visitMethodInsn(Opcodes.INVOKESPECIAL, "java/lang/Enum", "<init>", "(Ljava/lang/String;I)V", false);
        init.visitInsn(Opcodes.RETURN);
        c.methods.add(init);
        final MethodNode start = new MethodNode(Opcodes.ACC_STATIC, "<clinit>", "()V", null, null);
        start.visitIntInsn(Opcodes.SIPUSH, constants.size());
        start.visitTypeInsn(Opcodes.ANEWARRAY, c.name);
        for (int i = 0; i < constants.size(); i++) {
            start.visitInsn(Opcodes.DUP);
            start.visitIntInsn(Opcodes.SIPUSH, i);
            start.visitTypeInsn(Opcodes.NEW, c.name);
            start.visitInsn(Opcodes.DUP);
            start.visitLdcInsn(constants.get(i).name);
            start.visitIntInsn(Opcodes.SIPUSH, i);
            start.visitMethodInsn(Opcodes.INVOKESPECIAL, c.name, "<init>", "(Ljava/lang/String;I)V", false);
            start.visitInsn(Opcodes.DUP);
            start.visitFieldInsn(Opcodes.PUTSTATIC, c.name, constants.get(i).name, self);
            start.visitInsn(Opcodes.AASTORE);
        }
        start.visitFieldInsn(Opcodes.PUTSTATIC, c.name, "$VALUES", "[" + self);
        start.visitInsn(Opcodes.RETURN);
        c.methods.add(start);
        final MethodNode values = new MethodNode(Opcodes.ACC_PUBLIC | Opcodes.ACC_STATIC, "values", "()[" + self, null, null);
        values.visitFieldInsn(Opcodes.GETSTATIC, c.name, "$VALUES", "[" + self);
        values.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "[" + self, "clone", "()Ljava/lang/Object;", false);
        values.visitTypeInsn(Opcodes.CHECKCAST, "[" + self);
        values.visitInsn(Opcodes.ARETURN);
        c.methods.add(values);
        final MethodNode valueOf = new MethodNode(Opcodes.ACC_PUBLIC | Opcodes.ACC_STATIC, "valueOf", "(Ljava/lang/String;)" + self, null, null);
        valueOf.visitLdcInsn(Type.getObjectType(c.name));
        valueOf.visitVarInsn(Opcodes.ALOAD, 0);
        valueOf.visitMethodInsn(Opcodes.INVOKESTATIC, "java/lang/Enum", "valueOf", "(Ljava/lang/Class;Ljava/lang/String;)Ljava/lang/Enum;", false);
        valueOf.visitTypeInsn(Opcodes.CHECKCAST, c.name);
        valueOf.visitInsn(Opcodes.ARETURN);
        c.methods.add(valueOf);
    }

    static void report(MethodNode m, String what) {
        m.visitLdcInsn(what.replace('/', '.'));
        m.visitMethodInsn(Opcodes.INVOKESTATIC, MARKER, "used", "(Ljava/lang/String;)V", false);
    }

    static void push(MethodNode m, Type t) {
        switch (t.getSort()) {
            case Type.LONG -> m.visitInsn(Opcodes.LCONST_0);
            case Type.FLOAT -> m.visitInsn(Opcodes.FCONST_0);
            case Type.DOUBLE -> m.visitInsn(Opcodes.DCONST_0);
            case Type.ARRAY, Type.OBJECT -> {
                m.visitInsn(Opcodes.ACONST_NULL);
                m.visitTypeInsn(Opcodes.CHECKCAST, t.getInternalName());
            }
            default -> m.visitInsn(Opcodes.ICONST_0);
        }
    }

    /**
     * A constructor that calls one of the superclass's: the one that takes the
     * same first parameters (Context, AttributeSet, ... or a message) if there
     * is one, else that with the fewest.
     */
    static boolean construct(MethodNode m, String parent, String report) {
        final ClassNode up = find(parent);
        if (up == null) return false;
        final Type[] given = Type.getArgumentTypes(m.desc);
        String best = null;
        boolean bestMatches = false;
        if (api.containsKey(parent) && !ours.containsKey(parent) && (report == null || !up.methods.stream().anyMatch(x -> x.name.equals("<init>") && visible(x.access))))
            best = MARKED;
        else
            for (MethodNode c : up.methods) {
                if (!c.name.equals("<init>") || (c.access & Opcodes.ACC_PRIVATE) != 0) continue;
                if (!visible(c.access) && !samePackage(parent, m, report)) continue;
                final Type[] takes = Type.getArgumentTypes(c.desc);
                boolean matches = takes.length <= given.length;
                for (int i = 0; matches && i < takes.length; i++) matches = takes[i].equals(given[i]);
                final int count = takes.length, bestCount = best == null ? 0 : Type.getArgumentTypes(best).length;
                if (best == null || matches && !bestMatches || matches == bestMatches && (matches ? count > bestCount : count < bestCount)) {
                    best = c.desc;
                    bestMatches = matches;
                }
            }
        if (best == null) return false;
        m.visitVarInsn(Opcodes.ALOAD, 0);
        int slot = 1;
        for (Type t : Type.getArgumentTypes(best)) {
            if (bestMatches) m.visitVarInsn(t.getOpcode(Opcodes.ILOAD), slot);
            else push(m, t);
            slot += t.getSize();
        }
        m.visitMethodInsn(Opcodes.INVOKESPECIAL, parent, "<init>", best, false);
        if (report != null) report(m, report);
        m.visitInsn(Opcodes.RETURN);
        return true;
    }

    static boolean samePackage(String parent, MethodNode m, String report) {
        if (report == null) return false;
        final String self = report.substring(0, report.indexOf(".<init>"));
        return self.substring(0, self.lastIndexOf('/')).equals(parent.substring(0, parent.lastIndexOf('/')));
    }

    static void forward(MethodNode m, ClassNode owner, MethodNode to) {
        final boolean isStatic = (m.access & Opcodes.ACC_STATIC) != 0;
        int slot = 0;
        if (!isStatic) m.visitVarInsn(Opcodes.ALOAD, slot++);
        for (Type t : Type.getArgumentTypes(m.desc)) {
            m.visitVarInsn(t.getOpcode(Opcodes.ILOAD), slot);
            slot += t.getSize();
        }
        final boolean itf = (owner.access & Opcodes.ACC_INTERFACE) != 0;
        m.visitMethodInsn(isStatic ? Opcodes.INVOKESTATIC : itf ? Opcodes.INVOKEINTERFACE : Opcodes.INVOKEVIRTUAL, owner.name, to.name, to.desc, itf);
        m.visitTypeInsn(Opcodes.CHECKCAST, Type.getReturnType(m.desc).getInternalName());
        m.visitInsn(Opcodes.ARETURN);
    }

    /** Methods that only set or return a value, with the field that holds it and its type. */
    static final Map<String, String[]> KEPT = new HashMap<>();

    /** Finds the pairs of setSomething(value) and getSomething() among the methods that `c` gets: they need no more than a field. */
    static void pair(ClassNode c, List<MethodNode> added) {
        for (MethodNode set : added) {
            final Type[] arguments = Type.getArgumentTypes(set.desc);
            if (!set.name.startsWith("set") || arguments.length != 1 || (set.access & Opcodes.ACC_STATIC) != 0) continue;
            final Type result = Type.getReturnType(set.desc);
            if (result.getSort() != Type.VOID && !result.getDescriptor().equals("L" + c.name + ";")) continue;
            final String what = set.name.substring(3);
            for (MethodNode get : added) {
                if ((get.access & Opcodes.ACC_STATIC) != 0 || !get.name.equals("get" + what) && !get.name.equals("is" + what)) continue;
                if (!get.desc.equals("()" + arguments[0].getDescriptor())) continue;
                final String field = "axrb$" + what;
                if (c.fields.stream().noneMatch(f -> f.name.equals(field))) {
                    c.fields.add(new FieldNode(Opcodes.ACC_PRIVATE | Opcodes.ACC_SYNTHETIC, field, arguments[0].getDescriptor(), null, null));
                }
                for (MethodNode m : List.of(set, get)) KEPT.put(c.name + "." + m.name + m.desc, new String[] {field, arguments[0].getDescriptor()});
            }
        }
    }

    static void keep(MethodNode m, String self, String field, String type) {
        m.visitVarInsn(Opcodes.ALOAD, 0);
        if (m.name.startsWith("set")) {
            m.visitVarInsn(Type.getType(type).getOpcode(Opcodes.ILOAD), 1);
            m.visitFieldInsn(Opcodes.PUTFIELD, self, field, type);
            if (m.desc.endsWith("V")) {
                m.visitInsn(Opcodes.RETURN);
            } else {
                m.visitVarInsn(Opcodes.ALOAD, 0);
                m.visitInsn(Opcodes.ARETURN);
            }
        } else {
            m.visitFieldInsn(Opcodes.GETFIELD, self, field, type);
            m.visitInsn(Type.getType(type).getOpcode(Opcodes.IRETURN));
        }
    }

    static void body(MethodNode m, String self, Map<String, ClassNode> made) {
        final String[] kept = KEPT.get(self + "." + m.name + m.desc);
        if (kept != null) {
            keep(m, self, kept[0], kept[1]);
            return;
        }
        report(m, self + "." + m.name);
        final Type r = Type.getReturnType(m.desc);
        if (r.getSort() == Type.VOID) {
            m.visitInsn(Opcodes.RETURN);
            return;
        }
        final String type = r.getSort() == Type.OBJECT ? r.getInternalName() : "";
        final boolean isStatic = (m.access & Opcodes.ACC_STATIC) != 0;
        final ClassNode result = made.get(type);
        if (r.getSort() == Type.ARRAY && r.getDimensions() == 1) {
            m.visitInsn(Opcodes.ICONST_0);
            final Type of = r.getElementType();
            if (of.getSort() == Type.OBJECT) m.visitTypeInsn(Opcodes.ANEWARRAY, of.getInternalName());
            else m.visitIntInsn(Opcodes.NEWARRAY, switch (of.getSort()) {
                case Type.BOOLEAN -> Opcodes.T_BOOLEAN;
                case Type.CHAR -> Opcodes.T_CHAR;
                case Type.BYTE -> Opcodes.T_BYTE;
                case Type.SHORT -> Opcodes.T_SHORT;
                case Type.LONG -> Opcodes.T_LONG;
                case Type.FLOAT -> Opcodes.T_FLOAT;
                case Type.DOUBLE -> Opcodes.T_DOUBLE;
                default -> Opcodes.T_INT;
            });
        } else if (type.equals("java/util/List") || type.equals("java/util/Collection") || type.equals("java/util/ArrayList")) {
            fresh(m, "java/util/ArrayList");
        } else if (type.equals("java/util/Set")) {
            fresh(m, "java/util/HashSet");
        } else if (type.equals("java/util/Map")) {
            fresh(m, "java/util/HashMap");
        } else if (!isStatic && type.equals(self) && (self.contains("Builder") || m.name.startsWith("set") || m.name.startsWith("add") || m.name.startsWith("put"))) {
            m.visitVarInsn(Opcodes.ALOAD, 0);
        } else if (result != null && (result.access & (Opcodes.ACC_ABSTRACT | Opcodes.ACC_INTERFACE | Opcodes.ACC_ENUM)) == 0 && makes(m.name)) {
            m.visitTypeInsn(Opcodes.NEW, type);
            m.visitInsn(Opcodes.DUP);
            m.visitInsn(Opcodes.ACONST_NULL);
            m.visitMethodInsn(Opcodes.INVOKESPECIAL, type, "<init>", MARKED, false);
        } else {
            push(m, r);
        }
        m.visitInsn(r.getOpcode(Opcodes.IRETURN));
    }

    static boolean makes(String name) {
        return name.startsWith("build") || name.startsWith("make") || name.startsWith("create") || name.startsWith("obtain") || name.startsWith("getInstance") || name.startsWith("newInstance")
                || name.equals("getDefault");
    }

    static void fresh(MethodNode m, String type) {
        m.visitTypeInsn(Opcodes.NEW, type);
        m.visitInsn(Opcodes.DUP);
        m.visitMethodInsn(Opcodes.INVOKESPECIAL, type, "<init>", "()V", false);
    }
}
