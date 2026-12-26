package java.io;

/**
 * java.io.File with Android's path semantics on the PC (patched into
 * java.base by AXRB's HLE runtime). Paths stay Unix paths ("/data/data/pkg"),
 * so Java code and the game's native code exchange the same strings, and every
 * operation runs on the host file the guest file system maps the path to.
 * Host paths (the JDK's own files: java.home, class path) keep working as
 * absolute paths; AxrbHost knows what they look like.
 */
final class AxrbFileSystem extends FileSystem {
    private final FileSystem host = AxrbHost.fileSystem();

    private static File hostFile(File f) {
        return new File(AxrbPaths.host(f.getPath()));
    }

    @Override
    public char getSeparator() {
        return '/';
    }

    @Override
    public char getPathSeparator() {
        // The JDK splits its own class and library paths with this.
        return AxrbHost.PATH_SEPARATOR;
    }

    @Override
    public String normalize(String path) {
        return AxrbHost.normalize(path);
    }

    @Override
    public int prefixLength(String path) {
        return AxrbHost.prefixLength(path);
    }

    @Override
    public String resolve(String parent, String child) {
        if (child.isEmpty()) return parent;
        if (child.startsWith("/")) {
            if (parent.equals("/") || parent.endsWith("/")) return parent + child.substring(1);
            return parent + child;
        }
        if (parent.equals("/") || parent.endsWith("/")) return parent + child;
        return parent + "/" + child;
    }

    @Override
    public String getDefaultParent() {
        return "/";
    }

    @Override
    public String fromURIPath(String path) {
        return AxrbHost.fromURIPath(path);
    }

    @Override
    public boolean isAbsolute(File f) {
        return AxrbHost.isAbsolute(f.getPath());
    }

    @Override
    public boolean isInvalid(File f) {
        return f.getPath().indexOf('\u0000') >= 0;
    }

    @Override
    public String resolve(File f) {
        if (isAbsolute(f)) return f.getPath();
        if (AxrbHost.isHost(f.getPath())) return host.resolve(new File(f.getPath()));
        // Android apps run with "/" as the working directory.
        return resolve("/", f.getPath());
    }

    @Override
    public String canonicalize(String path) throws IOException {
        if (AxrbHost.isHost(path)) return host.canonicalize(path);
        // Lexical normalisation, then the guest file system's symbolic links.
        StringBuilder out = new StringBuilder();
        for (String part : path.split("/")) {
            if (part.isEmpty() || part.equals(".")) continue;
            if (part.equals("..")) {
                int slash = out.lastIndexOf("/");
                out.setLength(Math.max(slash, 0));
                continue;
            }
            out.append('/').append(part);
        }
        String normal = out.length() == 0 ? "/" : out.toString();
        return AxrbPaths.canonical(normal);
    }

    @Override
    public int getBooleanAttributes(File f) {
        long known = AxrbPaths.query(f.getPath(), AxrbPaths.ATTRIBUTES);
        int attributes = known != AxrbPaths.UNANSWERED ? (int) known : host.getBooleanAttributes(hostFile(f));
        // Hidden is a Windows notion; Android hides dot files.
        attributes &= ~BA_HIDDEN;
        String name = f.getName();
        if (name.startsWith(".")) attributes |= BA_HIDDEN;
        return attributes;
    }

    @Override
    public boolean checkAccess(File f, int access) {
        return host.checkAccess(hostFile(f), access);
    }

    @Override
    public boolean setPermission(File f, int access, boolean enable, boolean owneronly) {
        return host.setPermission(hostFile(f), access, enable, owneronly);
    }

    @Override
    public long getLastModifiedTime(File f) {
        long known = AxrbPaths.query(f.getPath(), AxrbPaths.MODIFIED);
        return known != AxrbPaths.UNANSWERED ? known : host.getLastModifiedTime(hostFile(f));
    }

    @Override
    public long getLength(File f) {
        long known = AxrbPaths.query(f.getPath(), AxrbPaths.LENGTH);
        return known != AxrbPaths.UNANSWERED ? known : host.getLength(hostFile(f));
    }

    @Override
    public boolean createFileExclusively(String path) throws IOException {
        return host.createFileExclusively(AxrbPaths.host(path));
    }

    @Override
    public boolean delete(File f) {
        return host.delete(hostFile(f));
    }

    @Override
    public String[] list(File f) {
        return host.list(hostFile(f));
    }

    @Override
    public boolean createDirectory(File f) {
        return host.createDirectory(hostFile(f));
    }

    @Override
    public boolean rename(File f1, File f2) {
        File from = hostFile(f1), to = hostFile(f2);
        return host.rename(from, to) || AxrbHost.replace(from, to);
    }

    @Override
    public boolean setLastModifiedTime(File f, long time) {
        return host.setLastModifiedTime(hostFile(f), time);
    }

    @Override
    public boolean setReadOnly(File f) {
        return host.setReadOnly(hostFile(f));
    }

    @Override
    public File[] listRoots() {
        return new File[] {new File("/")};
    }

    @Override
    public long getSpace(File f, int t) {
        return host.getSpace(hostFile(f), t);
    }

    @Override
    public int getNameMax(String path) {
        return 255;
    }

    @Override
    public int compare(File f1, File f2) {
        return f1.getPath().compareTo(f2.getPath());
    }

    @Override
    public int hashCode(File f) {
        return f.getPath().hashCode() ^ 1234321;
    }
}
