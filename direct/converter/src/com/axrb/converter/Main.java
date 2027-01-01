package com.axrb.converter;

import com.googlecode.d2j.dex.Dex2jar;
import com.googlecode.d2j.node.DexClassNode;
import com.googlecode.d2j.reader.MultiDexFileReader;
import com.sun.management.OperatingSystemMXBean;
import java.io.BufferedOutputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.management.ManagementFactory;
import java.nio.channels.Channels;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.DirectoryStream;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.time.LocalDateTime;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Queue;
import java.util.Set;
import java.util.TreeSet;
import java.util.concurrent.Callable;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Label;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

/**
 * Converts an APK's DEX code into a jar for the desktop JVM.
 *
 * Each classes*.dex goes through dex2jar (with stack-map frames), then every
 * class is rewritten so Android-only calls reach AXRB's framework: native
 * library loading (System.loadLibrary would look for a library of the PC) and the
 * few java.* members that exist only in Android's core library, and calls of
 * interface methods are marked (Interfaces). Methods that
 * hold a lock are written so that HotSpot compiles them (LockedMethods). Java
 * resources from the APK (outside res/, assets/, lib/) are copied too.
 *
 * Several threads convert the classes (DexConverter). Should that fail, dex2jar
 * converts the files by itself, as it always does with AXRB_DIRECT_PARALLEL_DEX=0
 * in the environment. --check does both and compares every class.
 *
 * usage: Main <app.apk | code.dex> <out.jar> [<jar with other classes that the code uses>...]
 *        Main --check <app.apk | code.dex>...
 *        Main --patch-jdk <classes directory> [<JDK directory>]
 *        Main --patch-dex2jar <library.jar> <out.jar>
 */
public final class Main {
    private static final String ENVIRONMENT = "com/axrb/runtime/GuestEnvironment";
    private static final String LOADER = "com/axrb/runtime/NativeLoader";
    private static final String FDS = "com/axrb/runtime/FileDescriptors";
    /** The time of every file in the jar, so that the same code makes the same jar. */
    private static final LocalDateTime TIME = LocalDateTime.of(1980, 2, 1, 0, 0);
    /** More threads wait for the one that writes the jar. */
    private static final int MAX_THREADS = 8;
    /** How many classes a thread converts at a time. */
    private static final int PART = 32;
    /** Of a converting thread, in bytes: dex2jar follows nested expressions by recursion. Only what is used takes memory. */
    private static final long STACK_SIZE = 16 << 20;

    /** owner.name+desc -> replacement static call (owner, name, desc). */
    private static final Map<String, String[]> STATIC_REPLACEMENTS = new HashMap<>();

    static {
        replace("java/lang/System", "loadLibrary", "(Ljava/lang/String;)V", LOADER, "loadLibrary", "(Ljava/lang/String;)V");
        replace("java/lang/System", "load", "(Ljava/lang/String;)V", LOADER, "load", "(Ljava/lang/String;)V");
        replace("java/lang/System", "mapLibraryName", "(Ljava/lang/String;)Ljava/lang/String;", LOADER, "mapLibraryName",
                "(Ljava/lang/String;)Ljava/lang/String;");
        replace("java/lang/System", "getenv", "(Ljava/lang/String;)Ljava/lang/String;", ENVIRONMENT, "getenv", "(Ljava/lang/String;)Ljava/lang/String;");
        replace("java/lang/System", "getenv", "()Ljava/util/Map;", ENVIRONMENT, "getenv", "()Ljava/util/Map;");
        // Instance calls become static calls taking the receiver first.
        replace("java/lang/ProcessBuilder", "environment", "()Ljava/util/Map;", ENVIRONMENT, "environment", "(Ljava/lang/ProcessBuilder;)Ljava/util/Map;");
        replace("java/lang/ProcessBuilder", "start", "()Ljava/lang/Process;", ENVIRONMENT, "start", "(Ljava/lang/ProcessBuilder;)Ljava/lang/Process;");
        for (String command : List.of("Ljava/lang/String;", "[Ljava/lang/String;")) {
            for (String rest : List.of("", "[Ljava/lang/String;", "[Ljava/lang/String;Ljava/io/File;")) {
                final String desc = command + rest + ")Ljava/lang/Process;";
                replace("java/lang/Runtime", "exec", "(" + desc, ENVIRONMENT, "exec", "(Ljava/lang/Runtime;" + desc);
            }
        }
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
        LockedMethods.dex2jarErrors();
        if ((args.length == 2 || args.length == 3) && args[0].equals("--patch-jdk")) {
            AppendingWrites.patch(Path.of(args[1]), args.length == 3 ? args[2] : null);
            patchJdk(Path.of(args[1]), args.length == 3 ? args[2] : null);
            PublicMembers.patch(Path.of(args[1]), args.length == 3 ? args[2] : null);
            SnapshotStreams.patch(Path.of(args[1]));
            DescriptorStreams.patch(Path.of(args[1]));
            Programs.patchJdk(Path.of(args[1]), args.length == 3 ? args[2] : null);
            return;
        }
        if (args.length == 3 && args[0].equals("--patch-dex2jar")) {
            patchDex2jar(Path.of(args[1]), Path.of(args[2]));
            return;
        }
        if (args.length >= 2 && args[0].equals("--check")) {
            if (!check(Arrays.asList(args).subList(1, args.length))) System.exit(1);
            return;
        }
        if (args.length < 2) {
            System.err.println("usage: Main <app.apk> <out.jar> [<jar>...]");
            System.exit(2);
        }
        final List<ZipFile> more = otherJars();
        for (int i = 2; i < args.length; ++i) more.add(new ZipFile(args[i]));
        if ("0".equals(System.getenv("AXRB_DIRECT_PARALLEL_DEX"))) convert(Path.of(args[0]), Path.of(args[1]), more, Main::oneByOne);
        else convert(Path.of(args[0]), Path.of(args[1]), more, Main::parallel, Main::oneByOne);
    }

    /** The jars whose classes any app uses, which may refer to them: the framework's, if it is there. */
    private static List<ZipFile> otherJars() throws Exception {
        List<ZipFile> jars = new ArrayList<>();
        File framework = Path.of(Main.class.getProtectionDomain().getCodeSource().getLocation().toURI()).resolveSibling("framework.jar").toFile();
        if (framework.exists()) jars.add(new ZipFile(framework));
        return jars;
    }

    /** What the classes of all the DEX files need to know of each other when they are rewritten. */
    private static final class Program {
        private final Interfaces interfaces;
        private final Set<String> known = new HashSet<>();
        private final Map<String, String> parents = new HashMap<>();  // the superclass of each class

        Program(List<ZipFile> jars) {
            interfaces = new Interfaces(jars);
        }

        /** Of each DEX file, in their order: earlier ones win for duplicate classes (Android's order). */
        void add(List<DexClassNode> classes) {
            for (DexClassNode c : classes) {
                final String name = DexConverter.fileName(c.className);
                if (!known.add(name)) continue;
                if (c.superClass != null) parents.put(name, DexConverter.fileName(c.superClass));
                interfaces.add(name, c.access, c.interfaceNames == null ? new String[0]
                        : Arrays.stream(c.interfaceNames).map(DexConverter::fileName).toArray(String[]::new));
            }
        }

        /** The class as the app loads it, or the same array if nothing changed. */
        byte[] rewrite(byte[] converted) {
            return LockedMethods.fix(Main.rewrite(converted, interfaces), parents);
        }
    }

    /**
     * Writes the classes of the DEX files into the jar, adds their names to `classes` and returns how many were rewritten.
     * `program` is new, and knows none of the classes yet.
     */
    private interface Way {
        int convert(List<Callable<byte[]>> dexes, Program program, Set<String> classes, ZipOutputStream jar) throws Exception;
    }

    /** Converts `apk` in the first of the ways that works. A jar that is at `out` stays until the new one is complete. */
    private static void convert(Path apk, Path out, List<ZipFile> jars, Way... ways) throws Exception {
        final byte[] magic = new byte[4];
        try (InputStream in = Files.newInputStream(apk)) {
            in.readNBytes(magic, 0, 4);
        }
        final boolean dex = new String(magic, StandardCharsets.ISO_8859_1).equals("dex\n");
        List<Callable<byte[]>> dexes = new ArrayList<>();
        Map<String, byte[]> resources = new LinkedHashMap<>();
        Path temp = partOf(out);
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
            for (int i = 0;; ++i) {
                try {
                    write(ways[i], dexes, new Program(jars), resources, temp, out);
                    break;
                } catch (IOException e) {
                    throw e;  // The jar cannot be written, whoever converts.
                } catch (Throwable e) {
                    if (i + 1 == ways.length) throw e;
                    System.err.println("Several threads could not convert this, so one does it now: " + (e.getCause() != null ? e.getCause() : e));
                }
            }
        } catch (Throwable e) {
            temp.toFile().delete();  // The jar that is there stays.
            throw e;
        }
    }

    private static void write(Way way, List<Callable<byte[]>> dexes, Program program, Map<String, byte[]> resources, Path temp, Path out) throws Exception {
        Set<String> classes = new HashSet<>();
        final int rewritten;
        try (FileChannel file = FileChannel.open(temp, StandardOpenOption.CREATE, StandardOpenOption.TRUNCATE_EXISTING, StandardOpenOption.WRITE);
                ZipOutputStream jar = new ZipOutputStream(new BufferedOutputStream(Channels.newOutputStream(file), 1 << 16))) {
            rewritten = way.convert(dexes, program, classes, jar);
            for (Map.Entry<String, byte[]> e : resources.entrySet())
                if (!classes.contains(e.getKey())) write(jar, e.getKey(), e.getValue());
            jar.finish();
            jar.flush();
            file.force(true);  // Or a power failure can leave a jar of the right size without content.
        }
        Files.move(temp, out, StandardCopyOption.ATOMIC_MOVE);
        System.out.printf("%s: %d dex file(s), %d classes (%d rewritten), %d resources%n", out, dexes.size(), classes.size(), rewritten,
                          resources.size());
    }

    /** Where this process writes the jar `out`. Deletes what a process that was killed left there. */
    private static Path partOf(Path out) throws IOException {
        final String prefix = out.getFileName() + ".", suffix = ".part";
        try (DirectoryStream<Path> parts = Files.newDirectoryStream(out.toAbsolutePath().getParent(), part -> {
            final String name = part.getFileName().toString();
            return name.startsWith(prefix) && name.substring(prefix.length()).matches("\\d{1,18}\\.part");
        })) {
            for (Path part : parts) {
                final String name = part.getFileName().toString();
                if (ProcessHandle.of(Long.parseLong(name.substring(prefix.length(), name.length() - suffix.length()))).isEmpty())
                    part.toFile().delete();
            }
        }
        return out.resolveSibling(prefix + ProcessHandle.current().pid() + suffix);
    }

    /** dex2jar's own way: each DEX file at once, through a jar of its own. */
    private static int oneByOne(List<Callable<byte[]>> dexes, Program program, Set<String> classes, ZipOutputStream jar) throws Exception {
        int rewritten = 0;
        for (Callable<byte[]> dex : dexes) program.add(DexConverter.headers(MultiDexFileReader.open(dex.call())));
        Path work = Files.createTempDirectory("axrb-dex2jar"), converted = work.resolve("classes.jar");
        try {
            for (Callable<byte[]> dex : dexes) {
                Dex2jar.from(Constructors.marked(MultiDexFileReader.open(dex.call()))).computeFrames(true).skipDebug(false).to(converted);
                try (ZipFile zip = new ZipFile(converted.toFile())) {
                    for (Enumeration<? extends ZipEntry> e = zip.entries(); e.hasMoreElements();) {
                        ZipEntry entry = e.nextElement();
                        // Earlier dex files win for duplicate classes (Android's order).
                        if (!entry.getName().endsWith(".class") || !classes.add(entry.getName())) continue;
                        byte[] bytes = Constructors.restore(readAll(zip.getInputStream(entry))), patched = program.rewrite(bytes);
                        write(jar, entry.getName(), patched);
                        if (patched != bytes) ++rewritten;
                    }
                }
                Files.delete(converted);
            }
        } finally {
            converted.toFile().delete();
            work.toFile().delete();
        }
        return rewritten;
    }

    private record Converted(String name, byte[] bytes, boolean rewritten) {}

    /**
     * Several threads convert the classes, and this one writes them in the order of the
     * files, so that the jar does not depend on which thread was faster.
     */
    private static int parallel(List<Callable<byte[]>> dexes, Program program, Set<String> classes, ZipOutputStream jar) throws Exception {
        // The few methods with thousands of instructions take hundreds of MB each, which a small PC does not have eight times.
        final long gigabytes = ((OperatingSystemMXBean) ManagementFactory.getOperatingSystemMXBean()).getTotalMemorySize() >> 30;
        final int threads = (int) Math.max(1, Math.min(gigabytes, Math.min(Runtime.getRuntime().availableProcessors(), MAX_THREADS)));
        ExecutorService pool = Executors.newFixedThreadPool(threads, work -> {
            Thread thread = new Thread(null, work, "converter", STACK_SIZE);
            thread.setDaemon(true);
            return thread;
        });
        try {
            return parallel(dexes, program, classes, jar, pool, threads);
        } finally {
            pool.shutdownNow();  // After a failure, their memory is needed for the other way.
            pool.awaitTermination(1, TimeUnit.MINUTES);
        }
    }

    private static int parallel(List<Callable<byte[]>> dexes, Program program, Set<String> classes, ZipOutputStream jar, ExecutorService pool, int threads)
            throws Exception {
        List<Future<DexConverter>> opened = new ArrayList<>();
        for (Callable<byte[]> bytes : dexes) opened.add(pool.submit(() -> new DexConverter(bytes.call())));
        Queue<DexConverter> files = new ArrayDeque<>();
        for (Future<DexConverter> file : opened) {
            files.add(file.get());
            program.add(file.get().classes());
        }
        opened.clear();  // So each file is forgotten when its classes are converted.
        Queue<Future<List<Converted>>> parts = new ArrayDeque<>();
        int rewritten = 0;
        while (!files.isEmpty()) {
            DexConverter dex = files.remove();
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
                        if (Thread.interrupted()) throw new InterruptedException();
                        byte[] converted = Constructors.restore(dex.convert(e.getValue())), patched = program.rewrite(converted);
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

    /** Converts each file in both ways and compares the jars. Whether nothing differs. */
    private static boolean check(List<String> files) throws Exception {
        Path work = Files.createTempDirectory("axrb-converter-check"), jar = work.resolve("app.jar");
        int same = 0, different = 0, broken = 0, saved = 0, lost = 0;
        final List<ZipFile> others = otherJars();
        for (String file : files) {
            List<Map<String, String>> made = new ArrayList<>();
            for (Way way : List.<Way>of(Main::parallel, Main::oneByOne)) {
                Map<String, String> content = null;
                try {
                    convert(Path.of(file), jar, others, way);
                    content = new HashMap<>();
                    try (ZipFile zip = new ZipFile(jar.toFile())) {
                        for (ZipEntry entry : zip.stream().toList())
                            content.put(entry.getName(), new String(readAll(zip.getInputStream(entry)), StandardCharsets.ISO_8859_1)
                                    .replaceAll("\\$d2j\\$hex\\$[0-9a-f]{8}", "\\$d2j\\$hex"));  // random in dex2jar's own way
                    }
                } catch (Throwable e) {
                    System.out.println(file + ": " + (e.getCause() != null ? e.getCause() : e));
                }
                made.add(content);
                jar.toFile().delete();
            }
            Map<String, String> parallel = made.get(0), expected = made.get(1);
            if (parallel == null && expected == null) ++broken;
            else if (expected == null) ++saved;  // What is broken is a class that an earlier DEX file has as well.
            else if (parallel == null) ++lost;
            else {
                Set<String> names = new TreeSet<>(parallel.keySet());
                names.addAll(expected.keySet());
                for (String name : names) {
                    if (Objects.equals(parallel.get(name), expected.get(name))) {
                        ++same;
                    } else {
                        ++different;
                        System.out.println(file + ": " + name + " differs");
                    }
                }
            }
        }
        work.toFile().delete();
        System.out.printf("%d files the same, %d different; of %d inputs %d work in neither way, %d only in parallel, %d only in dex2jar's own%n",
                          same, different, files.size(), broken, saved, lost);
        return different == 0 && lost == 0;
    }

    /**
     * Classes of a JDK (the running one, or the one in the directory `jdk`,
     * which may be another system's) that open files by path and go past
     * java.io.File and the default file system of java.nio, with guest path
     * mapping (java.io.AxrbPaths, direct/framework/javabase). Written as class
     * files under `out` for --patch-module java.base.
     *
     * Streams and RandomAccessFile: their private open(String, ...) opens the
     * host's file. ZipFile (JarFile, "jar:" addresses, URLClassLoader): reads
     * the archive's attributes with the host's file system. Path.toFile(). In
     * a JDK for Windows also "file:" addresses, which get backslashes there, and streams
     * of Android's devices, which Windows does not have (AxrbHost.device).
     */
    static void patchJdk(Path out, String jdk) throws IOException {
        java.net.URI modules = java.net.URI.create("jrt:/");
        FileSystem jrt = jdk == null ? FileSystems.getFileSystem(modules) : FileSystems.newFileSystem(modules, Map.of("java.home", jdk));
        boolean windows = Files.exists(jrt.getPath("modules", "java.base", "java", "io", "WinNTFileSystem.class"));
        for (String name : new String[] {"FileInputStream", "FileOutputStream", "RandomAccessFile"}) {
            boolean stream = !name.equals("RandomAccessFile");
            patchClass(jrt, out, "java/io/" + name, 1, (access, method, desc, next) -> {
                if (!method.equals("open") || !desc.startsWith("(Ljava/lang/String;") || (access & Opcodes.ACC_NATIVE) != 0) return null;
                return new MethodVisitor(Opcodes.ASM9, next) {
                    @Override
                    public void visitCode() {
                        super.visitCode();
                        super.visitVarInsn(Opcodes.ALOAD, 1);
                        super.visitMethodInsn(Opcodes.INVOKESTATIC, "java/io/AxrbPaths", stream ? "hostOrDevice" : "host", PATH, false);
                        super.visitVarInsn(Opcodes.ASTORE, 1);
                    }
                };
            });
        }
        patchClass(jrt, out, "java/util/zip/ZipFile$Source", 1, (access, method, desc, next) -> !method.equals("get") ? null : new MethodVisitor(Opcodes.ASM9, next) {
            @Override
            public void visitMethodInsn(int opcode, String owner, String name, String desc, boolean itf) {
                super.visitMethodInsn(opcode, owner, name, desc, itf);
                if (owner.equals("java/io/File") && name.equals("getPath")) super.visitMethodInsn(Opcodes.INVOKESTATIC, "java/io/AxrbPaths", "host", PATH, false);
            }
        });
        // The default file system's paths are the host's (GuestFileSystemProvider), so toFile() found all of them to be another's.
        patchClass(jrt, out, "java/nio/file/Path", 1, (access, method, desc, next) -> !method.equals("toFile") ? null : new MethodVisitor(Opcodes.ASM9, next) {
            @Override
            public void visitMethodInsn(int opcode, String owner, String name, String desc, boolean itf) {
                if (name.equals("getDefault")) super.visitMethodInsn(opcode, "sun/nio/fs/DefaultFileSystemProvider", "theFileSystem", desc, false);
                else super.visitMethodInsn(opcode, owner, name, desc, itf);
            }
        });
        if (windows) {
            // if (AxrbHost.device(path, closed) is not null) return its answer.
            List<String> reads = List.of("read", "skip", "available", "readAllBytes", "readNBytes");
            patchClass(out, "java/io/FileInputStream", Files.readAllBytes(out.resolve("java/io/FileInputStream.class")), 7, (access, method, desc, next) -> !reads.contains(method) ? null : new MethodVisitor(Opcodes.ASM9, next) {
                @Override
                public void visitCode() {
                    super.visitCode();
                    Label file = new Label();
                    super.visitVarInsn(Opcodes.ALOAD, 0);
                    super.visitFieldInsn(Opcodes.GETFIELD, "java/io/FileInputStream", "path", "Ljava/lang/String;");
                    super.visitVarInsn(Opcodes.ALOAD, 0);
                    super.visitFieldInsn(Opcodes.GETFIELD, "java/io/FileInputStream", "closed", "Z");
                    super.visitMethodInsn(Opcodes.INVOKESTATIC, "java/io/AxrbHost", "device", "(Ljava/lang/String;Z)Ljava/io/InputStream;", false);
                    super.visitInsn(Opcodes.DUP);
                    super.visitJumpInsn(Opcodes.IFNULL, file);
                    int local = 1;
                    for (Type t : Type.getArgumentTypes(desc)) {
                        super.visitVarInsn(t.getOpcode(Opcodes.ILOAD), local);
                        local += t.getSize();
                    }
                    super.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/io/InputStream", method, desc, false);
                    super.visitInsn(Type.getReturnType(desc).getOpcode(Opcodes.IRETURN));
                    super.visitLabel(file);
                    super.visitFrame(Opcodes.F_SAME1, 0, null, 1, new Object[] {"java/io/InputStream"});
                    super.visitInsn(Opcodes.POP);
                }
            });
            // Without their replace('/', '\\'): java.io.File takes both in a host path, and only '/' in one of the guest's.
            for (String name : new String[] {"sun/net/www/protocol/file/Handler", "jdk/internal/loader/FileURLMapper"}) {
                patchClass(jrt, out, name, 1, (access, method, desc, next) -> !method.equals("getPath") && (!method.equals("openConnection") || !desc.contains("Proxy")) ? null : new MethodVisitor(Opcodes.ASM9, next) {
                    private int pushed;

                    @Override
                    public void visitIntInsn(int opcode, int operand) {
                        super.visitIntInsn(opcode, operand);
                        pushed = operand;
                    }

                    @Override
                    public void visitMethodInsn(int opcode, String owner, String name, String desc, boolean itf) {
                        if (pushed == '\\' && name.equals("replace") && desc.equals("(CC)Ljava/lang/String;")) super.visitInsn(Opcodes.POP2);
                        else super.visitMethodInsn(opcode, owner, name, desc, itf);
                    }
                });
            }
        }
        System.out.println("patched the JDK's file classes into " + out);
    }

    private static final String PATH = "(Ljava/lang/String;)Ljava/lang/String;";

    /** The changed code of a method; null leaves it as it is. */
    private interface MethodPatch {
        MethodVisitor visit(int access, String name, String desc, MethodVisitor next);
    }

    private static void patchClass(FileSystem jrt, Path out, String name, int methods, MethodPatch patch) throws IOException {
        patchClass(out, name, Files.readAllBytes(jrt.getPath("modules", "java.base", name + ".class")), methods, patch);
    }

    private static void patchClass(Path out, String name, byte[] bytes, int methods, MethodPatch patch) throws IOException {
        ClassReader reader = new ClassReader(bytes);
        ClassWriter writer = new ClassWriter(reader, ClassWriter.COMPUTE_MAXS);
        int[] patched = {0};
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String mname, String desc, String signature, String[] exceptions) {
                MethodVisitor next = super.visitMethod(access, mname, desc, signature, exceptions);
                MethodVisitor changed = patch.visit(access, mname, desc, next);
                if (changed == null) return next;
                ++patched[0];
                return changed;
            }
        }, 0);
        if (patched[0] != methods) throw new IOException(name + ": expected " + methods + " method(s) to change, found " + patched[0]);
        Path target = out.resolve(name + ".class");
        Files.createDirectories(target.getParent());
        Files.write(target, writer.toByteArray());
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
    static byte[] rewrite(byte[] bytes, Interfaces interfaces) {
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
                        if (!itf && (opcode == Opcodes.INVOKESTATIC || opcode == Opcodes.INVOKESPECIAL) && interfaces.contains(owner)) {
                            changed[0] = itf = true;
                            if (opcode == Opcodes.INVOKESPECIAL && !owner.equals(reader.getClassName())) {
                                owner = interfaces.through(reader.getInterfaces(), owner);
                                if (owner == null) {  // It comes from a superclass.
                                    owner = reader.getSuperName();
                                    itf = false;
                                }
                            }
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
