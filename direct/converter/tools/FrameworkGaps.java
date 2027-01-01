import java.io.InputStream;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.TreeSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.FieldVisitor;
import org.objectweb.asm.Handle;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * Lists the framework classes, methods and fields a converted app references
 * that AXRB's framework.jar does not provide (looking up superclasses and
 * interfaces, as the JVM resolves them).
 * usage: java -cp d2j-external.jar FrameworkGaps.java framework.jar app.jar [prefix...]
 */
public final class FrameworkGaps {
    static final class Info {
        String superName;
        String[] interfaces = new String[0];
        final Set<String> members = new HashSet<>();  // name + descriptor (fields: name + ":" + descriptor)
    }

    static final Map<String, Info> framework = new HashMap<>();
    static final Set<String> appClasses = new HashSet<>();

    public static void main(String[] args) throws Exception {
        String[] prefixes = args.length > 2 ? java.util.Arrays.copyOfRange(args, 2, args.length)
                                            : new String[] {"android/", "com/android/", "dalvik/", "org/json/", "org/xmlpull/"};
        read(args[0], true);
        read(args[1], false);
        Map<String, Set<String>> missing = new TreeMap<>();
        try (ZipFile app = new ZipFile(args[1])) {
            for (Enumeration<? extends ZipEntry> e = app.entries(); e.hasMoreElements();) {
                ZipEntry entry = e.nextElement();
                if (!entry.getName().endsWith(".class")) continue;
                try (InputStream in = app.getInputStream(entry)) {
                    String user = entry.getName().substring(0, entry.getName().length() - 6);
                    new ClassReader(in).accept(new ClassVisitor(Opcodes.ASM9) {
                        @Override
                        public void visit(int v, int a, String name, String sig, String superName, String[] interfaces) {
                            check(superName, null, user, missing, prefixes);
                            if (interfaces != null) for (String i : interfaces) check(i, null, user, missing, prefixes);
                        }

                        @Override
                        public MethodVisitor visitMethod(int a, String n, String d, String s, String[] x) {
                            return new MethodVisitor(Opcodes.ASM9) {
                                @Override
                                public void visitMethodInsn(int op, String owner, String name, String desc, boolean itf) {
                                    check(owner, name + desc, user, missing, prefixes);
                                }

                                @Override
                                public void visitFieldInsn(int op, String owner, String name, String desc) {
                                    check(owner, name + ":" + desc, user, missing, prefixes);
                                }

                                @Override
                                public void visitTypeInsn(int op, String type) {
                                    if (!type.startsWith("[")) check(type, null, user, missing, prefixes);
                                }

                                @Override
                                public void visitLdcInsn(Object value) {
                                    if (value instanceof org.objectweb.asm.Type t && t.getSort() == org.objectweb.asm.Type.OBJECT)
                                        check(t.getInternalName(), null, user, missing, prefixes);
                                    if (value instanceof Handle h) check(h.getOwner(), h.getName() + h.getDesc(), user, missing, prefixes);
                                }
                            };
                        }
                    }, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
                }
            }
        }
        for (Map.Entry<String, Set<String>> e : missing.entrySet()) {
            System.out.println(e.getKey());
            for (String m : e.getValue()) System.out.println("    " + m);
        }
    }

    static void read(String jar, boolean isFramework) throws Exception {
        try (ZipFile zip = new ZipFile(jar)) {
            for (Enumeration<? extends ZipEntry> e = zip.entries(); e.hasMoreElements();) {
                ZipEntry entry = e.nextElement();
                if (!entry.getName().endsWith(".class")) continue;
                try (InputStream in = zip.getInputStream(entry)) {
                    ClassReader reader = new ClassReader(in);
                    if (!isFramework) {
                        appClasses.add(reader.getClassName());
                        continue;
                    }
                    Info info = new Info();
                    reader.accept(new ClassVisitor(Opcodes.ASM9) {
                        @Override
                        public void visit(int v, int a, String name, String sig, String superName, String[] interfaces) {
                            info.superName = superName;
                            if (interfaces != null) info.interfaces = interfaces;
                        }

                        @Override
                        public MethodVisitor visitMethod(int a, String n, String d, String s, String[] x) {
                            info.members.add(n + d);
                            return null;
                        }

                        @Override
                        public FieldVisitor visitField(int a, String n, String d, String s, Object v) {
                            info.members.add(n + ":" + d);
                            return null;
                        }
                    }, ClassReader.SKIP_CODE);
                    framework.put(reader.getClassName(), info);
                }
            }
        }
    }

    static void check(String owner, String member, String user, Map<String, Set<String>> missing, String[] prefixes) {
        if (owner == null || appClasses.contains(owner)) return;
        boolean ours = false;
        for (String p : prefixes) ours |= owner.startsWith(p);
        if (!ours) return;
        if (!framework.containsKey(owner)) {
            missing.computeIfAbsent(owner + " (class)", k -> new TreeSet<>()).add("used by " + user);
            return;
        }
        if (member == null || resolves(owner, member)) return;
        missing.computeIfAbsent(owner, k -> new TreeSet<>()).add(member);
    }

    static boolean resolves(String owner, String member) {
        if (owner == null) return false;
        Info info = framework.get(owner);
        if (info == null) return jdkHas(owner, member);
        if (info.members.contains(member)) return true;
        if (resolves(info.superName, member)) return true;
        for (String i : info.interfaces) if (resolves(i, member)) return true;
        return false;
    }

    /** Whether a JDK class (the framework's superclasses end in java.lang.Object) declares or inherits the member. */
    static boolean jdkHas(String owner, String member) {
        Class<?> c;
        try {
            c = Class.forName(owner.replace('/', '.'), false, ClassLoader.getPlatformClassLoader());
        } catch (ClassNotFoundException e) {
            return false;
        }
        for (; c != null; c = c.getSuperclass()) {
            for (java.lang.reflect.Method m : c.getDeclaredMethods())
                if ((m.getName() + org.objectweb.asm.Type.getMethodDescriptor(m)).equals(member)) return true;
            for (java.lang.reflect.Constructor<?> m : c.getDeclaredConstructors())
                if (("<init>" + org.objectweb.asm.Type.getConstructorDescriptor(m)).equals(member)) return true;
            for (java.lang.reflect.Field f : c.getDeclaredFields())
                if ((f.getName() + ":" + org.objectweb.asm.Type.getDescriptor(f.getType())).equals(member)) return true;
            for (Class<?> i : c.getInterfaces())
                if (jdkHas(i.getName().replace('.', '/'), member)) return true;
        }
        return false;
    }
}
