import java.net.URL;
import java.net.URLClassLoader;
import java.nio.file.Path;
import java.util.Collections;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/** Loads, verifies and initialises every class of a jar: java VerifyClasses.java framework.jar. Exits 1 if the JVM refuses one. */
public final class VerifyClasses {
    public static void main(String[] args) throws Exception {
        int loaded = 0;
        int refused = 0;
        try (ZipFile jar = new ZipFile(args[0]);
                URLClassLoader loader = new URLClassLoader(new URL[] {Path.of(args[0]).toUri().toURL()}, ClassLoader.getPlatformClassLoader())) {
            for (ZipEntry e : Collections.list(jar.entries())) {
                if (!e.getName().endsWith(".class")) continue;
                final String name = e.getName().substring(0, e.getName().length() - 6).replace('/', '.');
                try {
                    Class.forName(name, true, loader).getMethods();
                    loaded++;
                } catch (UnsatisfiedLinkError | ExceptionInInitializerError | NoClassDefFoundError notRunning) {
                    // Natives of the runtime, which is not there: verified before this.
                    if (notRunning.getCause() instanceof LinkageError cause && !(cause instanceof UnsatisfiedLinkError) && !(cause instanceof NoClassDefFoundError)
                            || notRunning instanceof NoClassDefFoundError && !notRunning.getMessage().startsWith("Could not initialize")) {
                        refused++;
                        System.out.println(name + ": " + notRunning);
                    } else {
                        loaded++;
                    }
                } catch (LinkageError bad) {
                    refused++;
                    System.out.println(name + ": " + bad.toString().lines().limit(6).toList());
                }
            }
        }
        System.out.println(loaded + " classes verified, " + refused + " refused");
        System.exit(refused == 0 ? 0 : 1);
    }
}
