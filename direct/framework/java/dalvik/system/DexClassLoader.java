package dalvik.system;

/** A loader over DEX code at a given path (plugins); optimizedDirectory is ignored. */
public class DexClassLoader extends BaseDexClassLoader {
    public DexClassLoader(String dexPath, String optimizedDirectory, String librarySearchPath, ClassLoader parent) {
        super(dexPath, (java.io.File) null, librarySearchPath, parent);
    }
}
