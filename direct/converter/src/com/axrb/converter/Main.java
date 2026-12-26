package com.axrb.converter;

import com.googlecode.d2j.dex.Dex2jar;
import java.io.ByteArrayOutputStream;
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
 * few java.* members that exist only in Android's core library. Java
 * resources from the APK (outside res/, assets/, lib/) are copied too.
 *
 * usage: Main <app.apk | code.dex> <out.jar>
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
        if (args.length != 2) {
            System.err.println("usage: Main <app.apk> <out.jar>");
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
        Path temp = out.resolveSibling(out.getFileName() + ".part");
        try (ZipOutputStream jar = new ZipOutputStream(Files.newOutputStream(temp))) {
            for (Map.Entry<String, byte[]> e : classes.entrySet()) {
                byte[] bytes = e.getValue();
                byte[] patched = rewrite(bytes);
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
