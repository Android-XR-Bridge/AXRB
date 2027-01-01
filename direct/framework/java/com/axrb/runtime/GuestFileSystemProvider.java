package com.axrb.runtime;

import java.io.IOException;
import java.net.URI;
import java.nio.channels.SeekableByteChannel;
import java.nio.file.AccessMode;
import java.nio.file.CopyOption;
import java.nio.file.DirectoryStream;
import java.nio.file.FileStore;
import java.nio.file.FileSystem;
import java.nio.file.LinkOption;
import java.nio.file.OpenOption;
import java.nio.file.Path;
import java.nio.file.PathMatcher;
import java.nio.file.WatchService;
import java.nio.file.attribute.BasicFileAttributes;
import java.nio.file.attribute.FileAttribute;
import java.nio.file.attribute.FileAttributeView;
import java.nio.file.attribute.UserPrincipalLookupService;
import java.nio.file.spi.FileSystemProvider;
import java.util.Map;
import java.util.Set;

/**
 * java.nio's default file system for the app: the host's, except that paths
 * are named the guest's way. FileSystems.getDefault().getPath (Path.of,
 * File.toPath) maps an absolute Android path ("/storage/emulated/0/...")
 * to the host file the guest file system has there, as java.io does
 * (java.io.AxrbPaths); the paths it returns are the host's, so every file
 * operation runs on the host provider as usual.
 *
 * Installed with -Djava.nio.file.spi.DefaultFileSystemProvider.
 */
public final class GuestFileSystemProvider extends FileSystemProvider {
    private final FileSystemProvider host;
    private final GuestFileSystem fileSystem;

    public GuestFileSystemProvider(FileSystemProvider host) {
        this.host = host;
        this.fileSystem = new GuestFileSystem(this, host.getFileSystem(URI.create("file:///")));
    }

    /**
     * The host path for a guest path (absolute Unix paths only; others are the
     * host's already). On macOS and Linux the runtime returns the host's own
     * absolute paths as they are.
     */
    static String map(String path) {
        if (path == null || path.isEmpty() || path.charAt(0) != '/' || (GuestFiles.WINDOWS && path.startsWith("//"))) return path;
        try {
            String host = GuestFiles.hostPath(path);
            return host != null ? host : path;
        } catch (UnsatisfiedLinkError e) {
            return path;  // the JVM is starting: only the host's paths are in use
        }
    }

    @Override
    public String getScheme() {
        return host.getScheme();
    }

    @Override
    public FileSystem newFileSystem(URI uri, Map<String, ?> env) throws IOException {
        return host.newFileSystem(uri, env);
    }

    @Override
    public FileSystem getFileSystem(URI uri) {
        return fileSystem;
    }

    @Override
    public Path getPath(URI uri) {
        if ("file".equalsIgnoreCase(uri.getScheme()) && uri.getPath() != null && !uri.getPath().matches("^/[A-Za-z]:.*")) {
            return fileSystem.getPath(uri.getPath());
        }
        return host.getPath(uri);
    }

    @Override
    public SeekableByteChannel newByteChannel(Path path, Set<? extends OpenOption> options, FileAttribute<?>... attrs)
            throws IOException {
        return host.newByteChannel(path, options, attrs);
    }

    @Override
    public DirectoryStream<Path> newDirectoryStream(Path dir, DirectoryStream.Filter<? super Path> filter) throws IOException {
        return host.newDirectoryStream(dir, filter);
    }

    @Override
    public void createDirectory(Path dir, FileAttribute<?>... attrs) throws IOException {
        host.createDirectory(dir, attrs);
    }

    @Override
    public void delete(Path path) throws IOException {
        host.delete(path);
    }

    @Override
    public void copy(Path source, Path target, CopyOption... options) throws IOException {
        host.copy(source, target, options);
    }

    @Override
    public void move(Path source, Path target, CopyOption... options) throws IOException {
        host.move(source, target, options);
    }

    @Override
    public boolean isSameFile(Path path, Path path2) throws IOException {
        return host.isSameFile(path, path2);
    }

    @Override
    public boolean isHidden(Path path) throws IOException {
        Path name = path.getFileName();
        return name != null && name.toString().startsWith(".");  // Android hides dot files
    }

    @Override
    public FileStore getFileStore(Path path) throws IOException {
        return host.getFileStore(path);
    }

    @Override
    public void checkAccess(Path path, AccessMode... modes) throws IOException {
        host.checkAccess(path, modes);
    }

    @Override
    public <V extends FileAttributeView> V getFileAttributeView(Path path, Class<V> type, LinkOption... options) {
        return host.getFileAttributeView(path, type, options);
    }

    @Override
    public <A extends BasicFileAttributes> A readAttributes(Path path, Class<A> type, LinkOption... options)
            throws IOException {
        return host.readAttributes(path, type, options);
    }

    @Override
    public Map<String, Object> readAttributes(Path path, String attributes, LinkOption... options) throws IOException {
        return host.readAttributes(path, attributes, options);
    }

    @Override
    public void setAttribute(Path path, String attribute, Object value, LinkOption... options) throws IOException {
        host.setAttribute(path, attribute, value, options);
    }

    /** The default FileSystem: the host's, with guest path names. */
    static final class GuestFileSystem extends FileSystem {
        private final GuestFileSystemProvider provider;
        private final FileSystem host;

        GuestFileSystem(GuestFileSystemProvider provider, FileSystem host) {
            this.provider = provider;
            this.host = host;
        }

        @Override
        public FileSystemProvider provider() {
            return provider;
        }

        @Override
        public void close() throws IOException {
            throw new UnsupportedOperationException();
        }

        @Override
        public boolean isOpen() {
            return true;
        }

        @Override
        public boolean isReadOnly() {
            return false;
        }

        @Override
        public String getSeparator() {
            return host.getSeparator();
        }

        @Override
        public Iterable<Path> getRootDirectories() {
            return host.getRootDirectories();
        }

        @Override
        public Iterable<FileStore> getFileStores() {
            return host.getFileStores();
        }

        @Override
        public Set<String> supportedFileAttributeViews() {
            return host.supportedFileAttributeViews();
        }

        @Override
        public Path getPath(String first, String... more) {
            String joined = first;
            if (more.length > 0) {
                StringBuilder sb = new StringBuilder(first);
                for (String part : more) {
                    if (part.isEmpty()) continue;
                    if (sb.length() > 0 && sb.charAt(sb.length() - 1) != '/') sb.append('/');
                    sb.append(part);
                }
                joined = sb.toString();
            }
            return host.getPath(map(joined));
        }

        @Override
        public PathMatcher getPathMatcher(String syntaxAndPattern) {
            return host.getPathMatcher(syntaxAndPattern);
        }

        @Override
        public UserPrincipalLookupService getUserPrincipalLookupService() {
            return host.getUserPrincipalLookupService();
        }

        @Override
        public WatchService newWatchService() throws IOException {
            return host.newWatchService();
        }
    }
}
