package java.io;

/**
 * AXRB's replacement of the JDK's DefaultFileSystem (patched into java.base):
 * java.io.File gets Android (Unix) path semantics; see AxrbFileSystem.
 */
final class DefaultFileSystem {
    private DefaultFileSystem() {}

    public static FileSystem getFileSystem() {
        return new AxrbFileSystem();
    }
}
