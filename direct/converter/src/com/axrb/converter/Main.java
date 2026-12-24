package com.axrb.converter;

import java.io.BufferedOutputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.time.LocalDateTime;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Queue;
import java.util.Set;
import java.util.concurrent.Callable;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * Converts an APK's DEX code into a jar for the desktop JVM.
 *
 * Each classes*.dex goes through dex2jar (with stack-map frames), then every
 * class is rewritten so Android-only calls reach AXRB's framework: native
 * library loading (System.loadLibrary would look for a library of the PC) and the
 * few java.* members that exist only in Android's core library. Java
 * resources from the APK (outside res/, assets/, lib/) are copied too.
 *
 * usage: Main <app.apk | code.dex> <out.jar>
 *        Main --patch-jdk <classes directory> [<JDK directory>]
 *        Main --patch-dex2jar <library.jar> <out.jar>
 */
public final class Main {
    private static final String LOADER = "com/axrb/runtime/NativeLoader";
    private static final String FDS = "com/axrb/runtime/FileDescriptors";
    /** The time of every file in the jar, so that the same code makes the same jar. */
    private static final LocalDateTime TIME = LocalDateTime.of(1980, 2, 1, 0, 0);
    /** More threads wait for the one that writes the jar. */
    private static final int MAX_THREADS = 8;
    /** How many classes a thread converts at a time. */
    private static final int PART = 32;

    /** owner.name+desc -> replacement static call (owner, name, desc). */
    private static final Map<String, String[]> STATIC_REPLACEMENTS = new HashMap<>();

    static {
        replace("java/lang/System", "loadLibrary", "(Ljava/lang/String;)V", LOADER, "loadLibrary", "(Ljava/lang/String;)V");
        replace("java/lang/System", "load", "(Ljava/lang/String;)V", LOADER, "load", "(Ljava/lang/String;)V");
        replace("java/lang/System", "mapLibraryName", "(Ljava/lang/String;)Ljava/lang/String;", LOADER, "mapLibraryName",
                "(Ljava/lang/String;)Ljava/lang/String;");
        // Instance calls become static calls taking the receiver first.
        replace("java/lang/Runtime", "loadLibrary", "(Ljava/lang/String;)V", LOADER, "runtimeLoadLibrary",
                "(Ljava/lang/Runtime;Ljava/lang/String;)V");
        replace("java/lang/Runtime", "load", "(Ljava/lang/String;)V", LOADER, "runtimeLoad", "(Ljava/lang/Runtime;Ljava/lang/String;)V");
        replace("java/io/FileDescriptor", "getInt$", "()I", FDS, "get", "(Ljava/io/FileDescriptor;)I");
        replace("java/io/FileDescriptor", "setInt$", "(I)V", FDS, "set", "(Ljava/io/FileDescriptor;I)V");
    }

    private static void replace(String owner, String name, String desc, String newOwner, String newName, String newDesc) {
        STATIC_REPLACEMENTS.put(owner + "." + name + desc, new String[] {newOwner, newName, newDesc});
    }

    public static void main(String[] args) throws Exception {
        if ((args.length == 2 || args.length == 3) && args[0].equals("--patch-jdk")) {
            patchJdk(Path.of(args[1]), args.length == 3 ? args[2] : null);
            return;
        }
        if (args.length == 3 && args[0].equals("--patch-dex2jar")) {
            patchDex2jar(Path.of(args[1]), Path.of(args[2]));
            return;
        }
        if (args.length != 2) {
            System.err.println("usage: Main <app.apk> <out.jar>");
            System.exit(2);
        }
        Path apk = Path.of(args[0]);
        Path out = Path.of(args[1]);
        final byte[] magic = new byte[4];
        try (InputStream in = Files.newInputStream(apk)) {
            in.readNBytes(magic, 0, 4);
        }
        final boolean dex = new String(magic, java.nio.charset.StandardCharsets.ISO_8859_1).equals("dex\n");
        List<Callable<byte[]>> dexes = new ArrayList<>();
        Map<String, byte[]> resources = new LinkedHashMap<>();
        Set<String> classes = new HashSet<>();
        int rewritten = 0;
        Path temp = out.resolveSibling(out.getFileName() + ".part");
        try (ZipFile zip = dex ? null : new ZipFile(apk.toFile())) {
            if (dex) {
                dexes.add(() -> Files.readAllBytes(apk));
            } else {
                List<String> names = new ArrayList<>();
                for (Enumeration<? extends ZipEntry> e = zip.entries(); e.hasMoreElements();) {
                    ZipEntry entry = e.nextElement();
                    String name = entry.getName();
                    if (name.matches("classes\\d*\\.dex")) names.add(name);
                    else if (isJavaResource(name) && !entry.isDirectory()) resources.put(name, readAll(zip.getInputStream(entry)));
                }
                names.sort((a, b) -> Integer.compare(dexIndex(a), dexIndex(b)));
                for (String name : names) dexes.add(() -> readAll(zip.getInputStream(zip.getEntry(name))));
            }
            try (ZipOutputStream jar = new ZipOutputStream(new BufferedOutputStream(Files.newOutputStream(temp), 1 << 16))) {
                rewritten = convert(dexes, classes, jar);
                for (Map.Entry<String, byte[]> e : resources.entrySet())
                    if (!classes.contains(e.getKey())) write(jar, e.getKey(), e.getValue());
            }
            Files.move(temp, out, StandardCopyOption.REPLACE_EXISTING);
        } catch (Throwable e) {
            temp.toFile().delete();  // The jar that is there stays.
            throw e;
        }
        System.out.printf("%s: %d dex file(s), %d classes (%d rewritten), %d resources%n", out, dexes.size(), classes.size(), rewritten,
                          resources.size());
    }

    private record Converted(String name, byte[] bytes, boolean rewritten) {}

    /**
     * Writes the classes of the DEX files into the jar and adds their names to
     * `classes`; returns how many were rewritten. Several threads convert them, and this
     * one writes them in the order of the files, so that the jar does not depend on which
     * thread was faster.
     */
    private static int convert(List<Callable<byte[]>> dexes, Set<String> classes, ZipOutputStream jar) throws Exception {
        final int threads = Math.min(Runtime.getRuntime().availableProcessors(), MAX_THREADS);
        ExecutorService pool = Executors.newFixedThreadPool(threads, work -> {
            Thread thread = new Thread(work, "converter");
            thread.setDaemon(true);  // The program ends when this thread fails.
            return thread;
        });
        Queue<Future<DexConverter>> files = new ArrayDeque<>();
        for (Callable<byte[]> bytes : dexes) files.add(pool.submit(() -> new DexConverter(bytes.call())));
        Queue<Future<List<Converted>>> parts = new ArrayDeque<>();
        int rewritten = 0;
        while (!files.isEmpty()) {
            DexConverter dex = files.remove().get();
            // Earlier dex files win for duplicate classes (Android's order).
            Map<String, Integer> found = new LinkedHashMap<>();
            for (int i = 0; i < dex.names().size(); ++i)
                if (!classes.contains(dex.names().get(i))) found.put(dex.names().get(i), i);
            classes.addAll(found.keySet());
            List<Map.Entry<String, Integer>> all = List.copyOf(found.entrySet());
            for (int at = 0; at < all.size(); at += PART) {
                List<Map.Entry<String, Integer>> part = all.subList(at, Math.min(at + PART, all.size()));
                if (parts.size() == 4 * threads) rewritten += write(jar, parts.remove());  // So only a few are in memory.
                parts.add(pool.submit(() -> {
                    List<Converted> done = new ArrayList<>();
                    for (Map.Entry<String, Integer> e : part) {
                        byte[] converted = dex.convert(e.getValue()), patched = rewrite(converted);
                        done.add(new Converted(e.getKey(), patched, patched != converted));
                    }
                    return done;
                }));
            }
        }
        while (!parts.isEmpty()) rewritten += write(jar, parts.remove());
        return rewritten;
    }

    private static int write(ZipOutputStream jar, Future<List<Converted>> part) throws Exception {
        int rewritten = 0;
        for (Converted c : part.get()) {
            write(jar, c.name, c.bytes);
            if (c.rewritten) ++rewritten;
        }
        return rewritten;
    }

    private static void write(ZipOutputStream jar, String name, byte[] bytes) throws IOException {
        ZipEntry entry = new ZipEntry(name);
        entry.setTimeLocal(TIME);
        jar.putNextEntry(entry);
        jar.write(bytes);
        jar.closeEntry();
    }

    /**
     * The java.io stream classes of a JDK (the running one, or the one in the
     * directory `jdk`, which may be another system's) with guest path mapping:
     * their private open(String, ...) first passes the path through
     * java.io.AxrbPaths.host (direct/framework/javabase). Written as class
     * files under `out` for --patch-module java.base.
     */
    static void patchJdk(Path out, String jdk) throws IOException {
        java.net.URI modules = java.net.URI.create("jrt:/");
        FileSystem jrt = jdk == null ? FileSystems.getFileSystem(modules) : FileSystems.newFileSystem(modules, Map.of("java.home", jdk));
        for (String name : new String[] {"FileInputStream", "FileOutputStream", "RandomAccessFile"}) {
            byte[] bytes = Files.readAllBytes(jrt.getPath("modules", "java.base", "java", "io", name + ".class"));
            ClassReader reader = new ClassReader(bytes);
            ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
            int[] patched = {0};
            reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
                @Override
                public MethodVisitor visitMethod(int access, String mname, String desc, String signature, String[] exceptions) {
                    MethodVisitor next = super.visitMethod(access, mname, desc, signature, exceptions);
                    if (!mname.equals("open") || !desc.startsWith("(Ljava/lang/String;") || (access & Opcodes.ACC_NATIVE) != 0) return next;
                    ++patched[0];
                    return new MethodVisitor(Opcodes.ASM9, next) {
                        @Override
                        public void visitCode() {
                            super.visitCode();
                            super.visitVarInsn(Opcodes.ALOAD, 1);
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, "java/io/AxrbPaths", "host", "(Ljava/lang/String;)Ljava/lang/String;", false);
                            super.visitVarInsn(Opcodes.ASTORE, 1);
                        }
                    };
                }
            }, 0);
            if (patched[0] != 1) throw new IOException(name + ": expected one open(String...) method, found " + patched[0]);
            Path target = out.resolve("java/io/" + name + ".class");
            Files.createDirectories(target.getParent());
            Files.write(target, writer.toByteArray());
        }
        System.out.println("patched java.io streams into " + out);
    }

    /**
     * A library of dex2jar whose hash sets and maps keep the order in which things
     * were put into them. Many of them hold objects without a hash code of their own,
     * so their order, and with it the local variables of the converted methods, is
     * another one on every thread and in every run.
     */
    static void patchDex2jar(Path library, Path out) throws IOException {
        final Map<String, String> ordered = Map.of("java/util/HashSet", "java/util/LinkedHashSet", "java/util/HashMap", "java/util/LinkedHashMap");
        int[] patched = {0};
        try (ZipFile zip = new ZipFile(library.toFile());
                ZipOutputStream jar = new ZipOutputStream(new BufferedOutputStream(Files.newOutputStream(out)))) {
            for (Enumeration<? extends ZipEntry> e = zip.entries(); e.hasMoreElements();) {
                ZipEntry entry = e.nextElement();
                byte[] bytes = readAll(zip.getInputStream(entry));
                if (entry.getName().endsWith(".class")) {
                    ClassReader reader = new ClassReader(bytes);
                    ClassWriter writer = new ClassWriter(reader, 0);
                    reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
                        @Override
                        public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                            return new MethodVisitor(Opcodes.ASM9, super.visitMethod(access, name, desc, signature, exceptions)) {
                                @Override
                                public void visitTypeInsn(int opcode, String type) {
                                    if (opcode == Opcodes.NEW && ordered.containsKey(type)) {
                                        ++patched[0];
                                        type = ordered.get(type);
                                    }
                                    super.visitTypeInsn(opcode, type);
                                }

                                @Override
                                public void visitMethodInsn(int opcode, String owner, String mname, String mdesc, boolean itf) {
                                    if (mname.equals("<init>")) owner = ordered.getOrDefault(owner, owner);
                                    super.visitMethodInsn(opcode, owner, mname, mdesc, itf);
                                }
                            };
                        }
                    }, 0);
                    bytes = writer.toByteArray();
                }
                write(jar, entry.getName(), bytes);
            }
        }
        if (patched[0] == 0) throw new IOException(library + ": no hash sets found");
        System.out.println(library.getFileName() + ": " + patched[0] + " hash sets and maps with an order");
    }

    private static int dexIndex(String name) {
        String digits = name.replaceAll("\\D", "");
        return digits.isEmpty() ? 1 : Integer.parseInt(digits);
    }

    private static boolean isJavaResource(String name) {
        if (name.endsWith(".dex") || name.equals("AndroidManifest.xml") || name.equals("resources.arsc")) return false;
        if (name.startsWith("res/") || name.startsWith("assets/") || name.startsWith("lib/")) return false;
        if (name.startsWith("META-INF/") && (name.endsWith(".SF") || name.endsWith(".RSA") || name.endsWith(".EC") ||
                                              name.endsWith(".DSA") || name.endsWith("MANIFEST.MF")))
            return false;
        return true;
    }

    /** The class with replaced calls, or the same array if nothing changed. */
    static byte[] rewrite(byte[] bytes) {
        ClassReader reader = new ClassReader(bytes);
        boolean[] changed = {false};
        ClassWriter writer = new ClassWriter(reader, 0);
        ClassVisitor visitor = new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String signature, String[] exceptions) {
                MethodVisitor next = super.visitMethod(access, name, desc, signature, exceptions);
                return new MethodVisitor(Opcodes.ASM9, next) {
                    @Override
                    public void visitMethodInsn(int opcode, String owner, String mname, String mdesc, boolean itf) {
                        String[] target = STATIC_REPLACEMENTS.get(owner + "." + mname + mdesc);
                        if (target != null && (opcode == Opcodes.INVOKESTATIC || opcode == Opcodes.INVOKEVIRTUAL)) {
                            changed[0] = true;
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, target[0], target[1], target[2], false);
                            return;
                        }
                        super.visitMethodInsn(opcode, owner, mname, mdesc, itf);
                    }
                };
            }
        };
        reader.accept(visitor, 0);
        return changed[0] ? writer.toByteArray() : bytes;
    }

    private static byte[] readAll(InputStream in) throws IOException {
        try (in) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            in.transferTo(out);
            return out.toByteArray();
        }
    }

    @SuppressWarnings("unused")
    private static void copy(InputStream in, OutputStream out) throws IOException {
        in.transferTo(out);
    }
}
