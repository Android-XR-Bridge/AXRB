package dalvik.system;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;

/** A loader over DEX code in memory. The converter reads files, so it goes through temporary ones. */
public final class InMemoryDexClassLoader extends BaseDexClassLoader {
    public InMemoryDexClassLoader(ByteBuffer dexBuffer, ClassLoader parent) {
        this(new ByteBuffer[] {dexBuffer}, null, parent);
    }

    public InMemoryDexClassLoader(ByteBuffer[] dexBuffers, ClassLoader parent) {
        this(dexBuffers, null, parent);
    }

    public InMemoryDexClassLoader(ByteBuffer[] dexBuffers, String librarySearchPath, ClassLoader parent) {
        super(write(dexBuffers), (File) null, librarySearchPath, parent);
    }

    private static String write(ByteBuffer[] buffers) {
        final StringBuilder path = new StringBuilder();
        final File dir = android.app.ActivityThread.currentApplication().getCodeCacheDir();
        try {
            for (ByteBuffer b : buffers) {
                final File file = File.createTempFile("memory", ".dex", dir);
                file.deleteOnExit();
                final byte[] bytes = new byte[b.remaining()];
                b.duplicate().get(bytes);
                try (FileOutputStream out = new FileOutputStream(file)) {
                    out.write(bytes);
                }
                path.append(path.length() == 0 ? "" : ":").append(file.getPath());
            }
        } catch (IOException e) {
            throw new RuntimeException("cannot keep the DEX code", e);
        }
        return path.toString();
    }
}
