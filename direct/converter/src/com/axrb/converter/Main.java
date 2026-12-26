package com.axrb.converter;

import com.googlecode.d2j.dex.Dex2jar;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.StandardCopyOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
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
 * few java.* members that exist only in Android's core library, and calls of
 * interface methods are marked (Interfaces). Java
 * resources from the APK (outside res/, assets/, lib/) are copied too.
 *
 * usage: Main <app.apk | code.dex> <out.jar> [<jar with other classes that the code uses>...]
 *        Main --patch-jdk <classes directory> [<JDK directory>]
 */
public final class Main {
    private static final String LOADER = "com/axrb/runtime/NativeLoader";
    private static final String FDS = "com/axrb/runtime/FileDescriptors";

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
        if (args.length < 2) {
            System.err.println("usage: Main <app.apk> <out.jar> [<jar>...]");
            System.exit(2);
        }
        Path apk = Path.of(args[0]);
        Path out = Path.of(args[1]);
        Path work = Files.createTempDirectory("axrb-dex2jar");
        int dexCount = 0, classCount = 0, rewritten = 0;
        Map<String, byte[]> resources = new HashMap<>();
        final byte[] magic = new byte[4];
        try (InputStream in = Files.newInputStream(apk)) {
            in.readNBytes(magic, 0, 4);
        }
        if (new String(magic, java.nio.charset.StandardCharsets.ISO_8859_1).equals("dex\n")) {
            Dex2jar.from(Files.readAllBytes(apk)).computeFrames(true).skipDebug(false).to(work.resolve("classes"));
            ++dexCount;
        } else try (ZipFile zip = new ZipFile(apk.toFile())) {
            List<String> dexes = new ArrayList<>();
            for (Enumeration<? extends ZipEntry> e = zip.entries(); e.hasMoreElements();) {
                ZipEntry entry = e.nextElement();
                String name = entry.getName();
                if (name.matches("classes\\d*\\.dex")) dexes.add(name);
                else if (isJavaResource(name) && !entry.isDirectory()) resources.put(name, readAll(zip.getInputStream(entry)));
            }
            dexes.sort((a, b) -> Integer.compare(dexIndex(a), dexIndex(b)));
            for (String dex : dexes) {
                Path classes = work.resolve(dex.replace(".dex", ""));
                Dex2jar.from(readAll(zip.getInputStream(zip.getEntry(dex)))).computeFrames(true).skipDebug(false).to(classes);
                ++dexCount;
            }
        }
        // Earlier dex files win for duplicate classes (Android's order).
        Map<String, byte[]> classes = new HashMap<>();
        List<Path> roots = new ArrayList<>();
        try (var stream = Files.list(work)) {
            stream.sorted((a, b) -> Integer.compare(dexIndex(a.getFileName() + ".dex"), dexIndex(b.getFileName() + ".dex"))).forEach(roots::add);
        }
        for (Path root : roots) {
            List<Path> files = new ArrayList<>();
            if (Files.isDirectory(root)) {
                Files.walkFileTree(root, new SimpleFileVisitor<>() {
                    @Override
                    public FileVisitResult visitFile(Path file, BasicFileAttributes attrs) {
                        files.add(file);
                        return FileVisitResult.CONTINUE;
                    }
                });
                for (Path file : files) {
                    String name = root.relativize(file).toString().replace('\\', '/');
                    if (!name.endsWith(".class") || classes.containsKey(name)) continue;
                    classes.put(name, Files.readAllBytes(file));
                }
            } else {
                // dex2jar wrote a jar.
                try (FileSystem fs = FileSystems.newFileSystem(root)) {
                    Path top = fs.getPath("/");
                    Files.walkFileTree(top, new SimpleFileVisitor<>() {
                        @Override
                        public FileVisitResult visitFile(Path file, BasicFileAttributes attrs) throws IOException {
                            String name = top.relativize(file).toString();
                            if (name.endsWith(".class") && !classes.containsKey(name)) classes.put(name, Files.readAllBytes(file));
                            return FileVisitResult.CONTINUE;
                        }
                    });
                }
            }
        }
        List<ZipFile> jars = new ArrayList<>();
        File framework = Path.of(Main.class.getProtectionDomain().getCodeSource().getLocation().toURI()).resolveSibling("framework.jar").toFile();
        if (framework.exists()) jars.add(new ZipFile(framework));
        for (int i = 2; i < args.length; ++i) jars.add(new ZipFile(args[i]));
        Interfaces interfaces = new Interfaces(jars);
        for (byte[] bytes : classes.values()) {
            ClassReader reader = new ClassReader(bytes);
            interfaces.add(reader.getClassName(), reader.getAccess(), reader.getInterfaces());
        }
        Path temp = out.resolveSibling(out.getFileName() + ".part");
        try (ZipOutputStream jar = new ZipOutputStream(Files.newOutputStream(temp))) {
            for (Map.Entry<String, byte[]> e : classes.entrySet()) {
                byte[] bytes = e.getValue();
                byte[] patched = rewrite(bytes, interfaces);
                if (patched != bytes) ++rewritten;
                jar.putNextEntry(new ZipEntry(e.getKey()));
                jar.write(patched);
                jar.closeEntry();
                ++classCount;
            }
            for (Map.Entry<String, byte[]> e : resources.entrySet()) {
                if (classes.containsKey(e.getKey())) continue;
                jar.putNextEntry(new ZipEntry(e.getKey()));
                jar.write(e.getValue());
                jar.closeEntry();
            }
        }
        Files.move(temp, out, StandardCopyOption.REPLACE_EXISTING);
        deleteTree(work);
        System.out.printf("%s: %d dex file(s), %d classes (%d rewritten), %d resources%n", out, dexCount, classCount, rewritten,
                          resources.size());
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

    private static void deleteTree(Path root) throws IOException {
        if (!Files.exists(root)) return;
        Files.walkFileTree(root, new SimpleFileVisitor<>() {
            @Override
            public FileVisitResult visitFile(Path file, BasicFileAttributes attrs) throws IOException {
                Files.delete(file);
                return FileVisitResult.CONTINUE;
            }

            @Override
            public FileVisitResult postVisitDirectory(Path dir, IOException e) throws IOException {
                Files.delete(dir);
                return FileVisitResult.CONTINUE;
            }
        });
    }

    @SuppressWarnings("unused")
    private static void copy(InputStream in, OutputStream out) throws IOException {
        in.transferTo(out);
    }
}
