package com.axrb.converter;

import com.googlecode.d2j.Field;
import com.googlecode.d2j.Method;
import com.googlecode.d2j.converter.IR2JConverter;
import com.googlecode.d2j.dex.ExDex2Asm;
import com.googlecode.d2j.dex.LambadaNameSafeClassAdapter;
import com.googlecode.d2j.node.DexClassNode;
import com.googlecode.d2j.node.DexFileNode;
import com.googlecode.d2j.node.DexMethodNode;
import com.googlecode.d2j.reader.BaseDexFileReader;
import com.googlecode.d2j.reader.DexFileReader;
import com.googlecode.d2j.reader.MultiDexFileReader;
import com.googlecode.d2j.visitors.DexClassVisitor;
import com.googlecode.d2j.visitors.DexFieldVisitor;
import com.googlecode.d2j.visitors.DexMethodVisitor;
import com.googlecode.dex2jar.ir.IrMethod;
import com.googlecode.dex2jar.tools.Constants;
import java.io.IOException;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Queue;
import java.util.Set;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.stream.Collectors;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;

/**
 * One DEX file for dex2jar, converted class by class: what Dex2jar.from(dex)
 * .computeFrames(true).skipDebug(false).to(jar) does, with the classes left in
 * memory, where any thread can convert any of them. Only what the classes need to
 * know of each other is read ahead; their code is read when they are converted, so
 * that a large file does not have to fit into memory at once.
 */
final class DexConverter extends ExDex2Asm {
    private static final int CONFIG = DexFileReader.COMPUTE_FRAMES | DexFileReader.IGNORE_READ_EXCEPTION;

    /** Ends the reading of a class before its fields and methods. The reader does not handle errors. */
    private static final class EndOfHeader extends Error {
        EndOfHeader() {
            super(null, null, false, false);
        }
    }

    private static final EndOfHeader END_OF_HEADER = new EndOfHeader();

    private final byte[] dex;
    /** Those that no thread uses. A reader has a position, so each serves one thread at a time. */
    private final Queue<BaseDexFileReader> readers = new ConcurrentLinkedQueue<>();
    private final int version;
    private final List<String> names;
    private final List<DexClassNode> classes;
    private final Map<String, String> parents;
    private final Map<String, Clz> infos;

    DexConverter(byte[] dex) throws IOException {
        super(null);
        this.dex = dex;
        BaseDexFileReader reader = MultiDexFileReader.open(dex);
        version = reader.getDexVersion();
        names = reader.getClassNames().stream().map(name -> fileName(name) + ".class").toList();
        DexFileNode file = new DexFileNode();
        file.clzs.addAll(classes = headers(reader));
        parents = file.clzs.stream().filter(c -> c.superClass != null)
                .collect(Collectors.toMap(c -> internalName(c.className), c -> internalName(c.superClass)));
        infos = collectClzInfo(file);
        readers.add(reader);
    }

    /** The classes of a DEX file without their fields and methods. */
    static List<DexClassNode> headers(BaseDexFileReader reader) {
        DexFileNode file = new DexFileNode() {
            @Override
            public DexClassVisitor visit(int access, String name, String superName, String[] interfaces) {
                DexClassNode node = new DexClassNode(access, name, superName, interfaces) {
                    @Override
                    public DexFieldVisitor visitField(int access, Field field, Object value) {
                        throw END_OF_HEADER;
                    }

                    @Override
                    public DexMethodVisitor visitMethod(int access, Method method) {
                        throw END_OF_HEADER;
                    }
                };
                clzs.add(node);
                return node;
            }
        };
        final int count = reader.getClassNames().size();
        for (int i = 0; i < count; ++i) {
            try {
                reader.accept(file, i, DexFileReader.SKIP_CODE);
            } catch (EndOfHeader | RuntimeException e) {
                // An unreadable class is reported when it is converted.
            }
        }
        return file.clzs;
    }

    /** The name of a class in its class file, where LambadaNameSafeClassAdapter leaves no hyphen. */
    static String fileName(String descriptor) {
        return internalName(descriptor).replace('-', '_');
    }

    private static String internalName(String descriptor) {
        return descriptor.endsWith(";") ? descriptor.substring(1, descriptor.length() - 1) : descriptor;
    }

    /** The class files' names, in the order of the DEX file. */
    List<String> names() {
        return names;
    }

    /** The headers of the classes. */
    List<DexClassNode> classes() {
        return classes;
    }

    /** Class `index` as a class file, with its constructor calls marked (Constructors.restore). */
    byte[] convert(int index) throws IOException {
        BaseDexFileReader reader = readers.poll();
        if (reader == null) reader = MultiDexFileReader.open(dex);
        DexFileNode file = new DexFileNode();
        reader.accept(file, index, CONFIG);
        readers.add(reader);
        Constructors.mark(file.clzs.get(0));
        byte[][] result = {null};
        convertClass(version, file.clzs.get(0), name -> writer(result), infos);
        String name = new ClassReader(result[0]).getClassName() + ".class";
        if (!name.equals(names.get(index))) throw new IllegalStateException(name + " instead of " + names.get(index));
        return result[0];
    }

    private ClassVisitor writer(byte[][] result) {
        ClassWriter writer = new ClassWriter(ClassWriter.COMPUTE_FRAMES) {
            @Override
            protected String getCommonSuperClass(String a, String b) {
                if (a.equals(b)) return a;
                Set<String> above = new HashSet<>(Set.of(a));
                while (parents.containsKey(a)) above.add(a = parents.get(a));
                while (parents.containsKey(b)) {
                    b = parents.get(b);
                    if (above.contains(b)) return b;
                }
                try {
                    return super.getCommonSuperClass(a, b);
                } catch (Throwable notInTheJdk) {
                    return "java/util/Object";  // sic: so does Dex2jar
                }
            }
        };
        LambadaNameSafeClassAdapter names = new LambadaNameSafeClassAdapter(writer, false);
        return new ClassVisitor(Constants.ASM_VERSION, names) {
            @Override
            public void visitEnd() {
                super.visitEnd();
                try {
                    result[0] = writer.toByteArray();
                } catch (RuntimeException e) {
                    System.err.printf("ASM failed to generate .class file: %s%n", names.getClassName());
                    throw e;
                }
            }
        };
    }

    @Override
    public void optimize(IrMethod method) {
        T_CLEAN_LABEL.transform(method);
        T_DEAD_CODE.transform(method);
        T_REMOVE_LOCAL.transform(method);
        T_REMOVE_CONST.transform(method);
        T_ZERO.transform(method);
        if (T_NPE.transformReportChanged(method)) {
            T_DEAD_CODE.transform(method);
            T_REMOVE_LOCAL.transform(method);
            T_REMOVE_CONST.transform(method);
        }
        T_NEW.transform(method);
        T_FILL_ARRAY.transform(method);
        T_AGG.transform(method);
        T_MULTI_ARRAY.transform(method);
        T_VOID_INVOKE.transform(method);
        T_DEAD_CODE.transform(method);
        T_REMOVE_LOCAL.transform(method);
        T_REMOVE_CONST.transform(method);
        T_TYPE.transform(method);
        T_UNSSA.transform(method);
        T_IR_2_J_REG_ASSIGN.transform(method);
        T_TRIM_EX.transform(method);
    }

    @Override
    public void ir2j(IrMethod method, MethodVisitor out, ClzCtx context) {
        // Methods that dex2jar adds for large arrays are named with random numbers
        // otherwise, which depend on what was converted before.
        ClzCtx named = new ClzCtx() {
            @Override
            public String buildHexDecodeMethodName(String type) {
                context.hexDecodeMethodNamePrefix = String.format("$d2j$hex$%08x", classDescriptor.hashCode());
                return context.buildHexDecodeMethodName(type);
            }
        };
        named.classDescriptor = context.classDescriptor;
        new IR2JConverter().optimizeSynchronized(false).clzCtx(named).ir(method).asm(out).convert();
    }
}
