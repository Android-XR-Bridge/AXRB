package com.axrb.converter;

import java.io.IOException;
import java.io.InputStream;
import java.io.UncheckedIOException;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.concurrent.ConcurrentHashMap;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.Opcodes;

/**
 * Tells which classes that code refers to are interfaces. A class file marks each call of
 * an interface's method. DEX code does not for static, private and super calls, and
 * dex2jar leaves the mark out: IncompatibleClassChangeError when the call is reached.
 */
final class Interfaces {
    /** What is known of a class or interface. */
    private record Type(boolean isInterface, List<String> interfaces) {
        Type(int access, String[] interfaces) {
            this((access & Opcodes.ACC_INTERFACE) != 0, List.of(interfaces));
        }

        Type(InputStream file) throws IOException {
            this(new ClassReader(file));
        }

        private Type(ClassReader reader) {
            this(reader.getAccess(), reader.getInterfaces());
        }
    }

    private final Map<String, Optional<Type>> types = new ConcurrentHashMap<>();
    private final List<ZipFile> jars;

    /** Beside the classes of the JDK, those in the jars are known, and what add() is told. */
    Interfaces(List<ZipFile> jars) {
        this.jars = jars;
    }

    void add(String name, int access, String[] interfaces) {
        types.put(name, Optional.of(new Type(access, interfaces)));
    }

    private Optional<Type> type(String name) {
        return types.computeIfAbsent(name, n -> {
            final String file = n + ".class";
            try {
                for (ZipFile jar : jars) {
                    final ZipEntry entry = jar.getEntry(file);
                    if (entry == null) continue;
                    try (InputStream in = jar.getInputStream(entry)) {
                        return Optional.of(new Type(in));
                    }
                }
                try (InputStream in = ClassLoader.getPlatformClassLoader().getResourceAsStream(file)) {
                    return in == null ? Optional.empty() : Optional.of(new Type(in));
                }
            } catch (IOException e) {
                throw new UncheckedIOException(e);
            }
        });
    }

    /** False as well for a class that is not there. */
    boolean contains(String name) {
        return !name.startsWith("[") && type(name).map(Type::isInterface).orElse(false);
    }

    /**
     * The one of the interfaces that is `name` or extends it, or null. Android finds the
     * method of a super call in any interface that the class has; HotSpot wants one that
     * the class itself names.
     */
    String through(String[] interfaces, String name) {
        for (String i : interfaces)
            if (extended(i, name)) return i;
        return null;
    }

    private boolean extended(String i, String name) {
        return i.equals(name) || type(i).map(Type::interfaces).orElse(List.of()).stream().anyMatch(above -> extended(above, name));
    }
}
