package android.system;

import com.axrb.runtime.FileDescriptors;
import com.axrb.runtime.OsHost;
import java.io.FileDescriptor;
import java.io.InterruptedIOException;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.SocketAddress;
import java.net.SocketException;
import java.net.UnknownHostException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/** The system calls, answered by the same layer that serves the game's native code. */
public final class Os {
    private static final long AT_FDCWD = -100;
    private static final long AT_SYMLINK_NOFOLLOW = 0x100;
    private static final long AT_REMOVEDIR = 0x200;

    private Os() {}

    private static long check(String name, long result) throws ErrnoException {
        if (result < 0 && result > -4096) throw new ErrnoException(name, (int) -result);
        return result;
    }

    private static long call(String name, int number, Object... arguments) throws ErrnoException {
        return check(name, OsHost.call(number, arguments));
    }

    /** A call that moves the descriptor's position, which Java's streams move too. */
    private static long moving(FileDescriptor fd, String name, int number, Object... arguments) throws ErrnoException {
        FileDescriptors.sync(fd);
        final long result = call(name, number, arguments);
        FileDescriptors.sync(fd);
        return result;
    }

    /** A read or write, which may wait until another thread closes the descriptor. */
    private static int waiting(FileDescriptor fd, String name, int number, byte[] bytes) throws ErrnoException, InterruptedIOException {
        try {
            return (int) moving(fd, name, number, number(fd), bytes, (long) bytes.length);
        } catch (ErrnoException e) {
            if (e.errno != OsConstants.ECANCELED) throw e;
            throw new InterruptedIOException(name + " interrupted by close() on another thread");
        }
    }

    private static long number(FileDescriptor fd) {
        return FileDescriptors.get(fd);
    }

    private static FileDescriptor descriptor(long number) {
        return FileDescriptors.of((int) number);
    }

    private static ByteBuffer struct(int size) {
        return ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN);
    }

    private static String text(byte[] bytes, int offset, int limit) {
        int end = offset;
        while (end < limit && bytes[end] != 0) end++;
        return new String(bytes, offset, end - offset, StandardCharsets.UTF_8);
    }

    // --- files --------------------------------------------------------------------

    public static FileDescriptor open(String path, int flags, int mode) throws ErrnoException {
        return descriptor(call("open", 56, AT_FDCWD, path, (long) flags, (long) mode));
    }

    public static void close(FileDescriptor fd) throws ErrnoException {
        call("close", 57, (long) FileDescriptors.release(fd));
    }

    public static FileDescriptor dup(FileDescriptor oldFd) throws ErrnoException {
        FileDescriptors.sync(oldFd);
        return descriptor(call("dup", 23, number(oldFd)));
    }

    public static FileDescriptor dup2(FileDescriptor oldFd, int newFd) throws ErrnoException {
        FileDescriptors.sync(oldFd);
        if (number(oldFd) == newFd) return descriptor(newFd);
        return descriptor(call("dup2", 24, number(oldFd), (long) newFd, 0L));
    }

    public static FileDescriptor[] pipe() throws ErrnoException {
        final ByteBuffer fds = struct(8);
        call("pipe", 59, fds.array(), 0L);
        return new FileDescriptor[] {descriptor(fds.getInt(0)), descriptor(fds.getInt(4))};
    }

    public static int fcntlInt(FileDescriptor fd, int cmd, int arg) throws ErrnoException {
        final int result = (int) call("fcntl", 25, number(fd), (long) cmd, (long) arg);
        if (cmd == OsConstants.F_SETFL) FileDescriptors.sync(fd);
        return result;
    }

    public static int read(FileDescriptor fd, byte[] bytes, int byteOffset, int byteCount) throws ErrnoException, InterruptedIOException {
        java.util.Objects.checkFromIndexSize(byteOffset, byteCount, bytes.length);
        final byte[] part = new byte[byteCount];
        final int count = waiting(fd, "read", 63, part);
        System.arraycopy(part, 0, bytes, byteOffset, count);
        return count;
    }

    public static int read(FileDescriptor fd, ByteBuffer buffer) throws ErrnoException, InterruptedIOException {
        final byte[] part = new byte[buffer.remaining()];
        final int count = read(fd, part, 0, part.length);
        buffer.put(part, 0, count);
        return count;
    }

    public static int pread(FileDescriptor fd, byte[] bytes, int byteOffset, int byteCount, long offset)
            throws ErrnoException, InterruptedIOException {
        java.util.Objects.checkFromIndexSize(byteOffset, byteCount, bytes.length);
        final byte[] part = new byte[byteCount];
        final int count = (int) call("pread", 67, number(fd), part, (long) byteCount, offset);
        System.arraycopy(part, 0, bytes, byteOffset, count);
        return count;
    }

    public static int pread(FileDescriptor fd, ByteBuffer buffer, long offset) throws ErrnoException, InterruptedIOException {
        final byte[] part = new byte[buffer.remaining()];
        final int count = pread(fd, part, 0, part.length, offset);
        buffer.put(part, 0, count);
        return count;
    }

    public static int readv(FileDescriptor fd, Object[] buffers, int[] offsets, int[] byteCounts) throws ErrnoException, InterruptedIOException {
        int total = 0;
        for (int i = 0; i < buffers.length; i++) {
            final byte[] part = new byte[byteCounts[i]];
            final int count = read(fd, part, 0, part.length);
            if (buffers[i] instanceof byte[]) {
                System.arraycopy(part, 0, (byte[]) buffers[i], offsets[i], count);
            } else {
                final ByteBuffer to = ((ByteBuffer) buffers[i]).duplicate();
                to.position(offsets[i]);
                to.put(part, 0, count);
            }
            total += count;
            if (count < part.length) break;
        }
        return total;
    }

    public static int write(FileDescriptor fd, byte[] bytes, int byteOffset, int byteCount) throws ErrnoException, InterruptedIOException {
        java.util.Objects.checkFromIndexSize(byteOffset, byteCount, bytes.length);
        return waiting(fd, "write", 64, Arrays.copyOfRange(bytes, byteOffset, byteOffset + byteCount));
    }

    public static int write(FileDescriptor fd, ByteBuffer buffer) throws ErrnoException, InterruptedIOException {
        final byte[] part = remaining(buffer);
        final int count = write(fd, part, 0, part.length);
        buffer.position(buffer.position() + count);
        return count;
    }

    public static int pwrite(FileDescriptor fd, byte[] bytes, int byteOffset, int byteCount, long offset)
            throws ErrnoException, InterruptedIOException {
        java.util.Objects.checkFromIndexSize(byteOffset, byteCount, bytes.length);
        return (int) call("pwrite", 68, number(fd), Arrays.copyOfRange(bytes, byteOffset, byteOffset + byteCount), (long) byteCount, offset);
    }

    public static int pwrite(FileDescriptor fd, ByteBuffer buffer, long offset) throws ErrnoException, InterruptedIOException {
        final byte[] part = remaining(buffer);
        final int count = pwrite(fd, part, 0, part.length, offset);
        buffer.position(buffer.position() + count);
        return count;
    }

    public static int writev(FileDescriptor fd, Object[] buffers, int[] offsets, int[] byteCounts) throws ErrnoException, InterruptedIOException {
        int total = 0;
        for (int i = 0; i < buffers.length; i++) {
            final byte[] part = new byte[byteCounts[i]];
            if (buffers[i] instanceof byte[]) {
                System.arraycopy((byte[]) buffers[i], offsets[i], part, 0, part.length);
            } else {
                final ByteBuffer from = ((ByteBuffer) buffers[i]).duplicate();
                from.position(offsets[i]);
                from.get(part);
            }
            final int count = write(fd, part, 0, part.length);
            total += count;
            if (count < part.length) break;
        }
        return total;
    }

    private static byte[] remaining(ByteBuffer buffer) {
        final byte[] bytes = new byte[buffer.remaining()];
        buffer.duplicate().get(bytes);
        return bytes;
    }

    public static long lseek(FileDescriptor fd, long offset, int whence) throws ErrnoException {
        return moving(fd, "lseek", 62, number(fd), offset, (long) whence);
    }

    public static void ftruncate(FileDescriptor fd, long length) throws ErrnoException {
        call("ftruncate", 46, number(fd), length);
    }

    public static void posix_fallocate(FileDescriptor fd, long offset, long length) throws ErrnoException {
        call("posix_fallocate", 47, number(fd), 0L, offset, length);
    }

    public static void fsync(FileDescriptor fd) throws ErrnoException {
        call("fsync", 82, number(fd));
    }

    public static void fdatasync(FileDescriptor fd) throws ErrnoException {
        call("fdatasync", 83, number(fd));
    }

    public static long sendfile(FileDescriptor outFd, FileDescriptor inFd, Int64Ref offset, long byteCount) throws ErrnoException {
        FileDescriptors.sync(outFd);
        if (offset == null) {
            final long sent = moving(inFd, "sendfile", 71, number(outFd), number(inFd), 0L, byteCount);
            FileDescriptors.sync(outFd);
            return sent;
        }
        final ByteBuffer at = struct(8).putLong(0, offset.value);
        final long sent = call("sendfile", 71, number(outFd), number(inFd), at.array(), byteCount);
        FileDescriptors.sync(outFd);
        offset.value = at.getLong(0);
        return sent;
    }

    public static FileDescriptor memfd_create(String name, int flags) throws ErrnoException {
        return descriptor(call("memfd_create", 279, name, (long) flags));
    }

    public static boolean isatty(FileDescriptor fd) {
        return OsHost.call(29, number(fd), 0x5401L, new byte[64]) == 0;  // TCGETS
    }

    public static boolean access(String path, int mode) throws ErrnoException {
        call("access", 48, AT_FDCWD, path, (long) mode);
        return true;
    }

    public static void chmod(String path, int mode) throws ErrnoException {
        call("chmod", 53, AT_FDCWD, path, (long) mode);
    }

    public static void fchmod(FileDescriptor fd, int mode) throws ErrnoException {
        call("fchmod", 52, number(fd), (long) mode);
    }

    public static void chown(String path, int uid, int gid) throws ErrnoException {
        call("chown", 54, AT_FDCWD, path, (long) uid, (long) gid, 0L);
    }

    public static void lchown(String path, int uid, int gid) throws ErrnoException {
        call("lchown", 54, AT_FDCWD, path, (long) uid, (long) gid, AT_SYMLINK_NOFOLLOW);
    }

    public static void fchown(FileDescriptor fd, int uid, int gid) throws ErrnoException {
        call("fchown", 55, number(fd), (long) uid, (long) gid);
    }

    public static void mkdir(String path, int mode) throws ErrnoException {
        call("mkdir", 34, AT_FDCWD, path, (long) mode);
    }

    public static void mkfifo(String path, int mode) throws ErrnoException {
        call("mkfifo", 33, AT_FDCWD, path, (long) (mode & 07777 | OsConstants.S_IFIFO), 0L);
    }

    public static void remove(String path) throws ErrnoException {
        final long result = OsHost.call(35, AT_FDCWD, path, 0L);
        if (result == -OsConstants.EISDIR || result == -OsConstants.EPERM) {
            call("remove", 35, AT_FDCWD, path, AT_REMOVEDIR);
        } else {
            check("remove", result);
        }
    }

    public static void rename(String oldPath, String newPath) throws ErrnoException {
        call("rename", 38, AT_FDCWD, oldPath, AT_FDCWD, newPath);
    }

    public static void link(String oldPath, String newPath) throws ErrnoException {
        call("link", 37, AT_FDCWD, oldPath, AT_FDCWD, newPath, 0L);
    }

    public static void symlink(String oldPath, String newPath) throws ErrnoException {
        call("symlink", 36, oldPath, AT_FDCWD, newPath);
    }

    public static String readlink(String path) throws ErrnoException {
        final byte[] target = new byte[4096];
        final long length = call("readlink", 78, AT_FDCWD, path, target, (long) target.length);
        return new String(target, 0, (int) length, StandardCharsets.UTF_8);
    }

    private static StructStat stat(ByteBuffer b) {
        return new StructStat(b.getLong(0), b.getLong(8), b.getInt(16), b.getInt(20) & 0xffffffffL, b.getInt(24), b.getInt(28), b.getLong(32),
                b.getLong(48), new StructTimespec(b.getLong(72), b.getLong(80)), new StructTimespec(b.getLong(88), b.getLong(96)),
                new StructTimespec(b.getLong(104), b.getLong(112)), b.getInt(56), b.getLong(64));
    }

    public static StructStat stat(String path) throws ErrnoException {
        final ByteBuffer b = struct(128);
        call("stat", 79, AT_FDCWD, path, b.array(), 0L);
        return stat(b);
    }

    public static StructStat lstat(String path) throws ErrnoException {
        final ByteBuffer b = struct(128);
        call("lstat", 79, AT_FDCWD, path, b.array(), AT_SYMLINK_NOFOLLOW);
        return stat(b);
    }

    public static StructStat fstat(FileDescriptor fd) throws ErrnoException {
        final ByteBuffer b = struct(128);
        call("fstat", 80, number(fd), b.array());
        return stat(b);
    }

    private static StructStatVfs statvfs(ByteBuffer b) {
        return new StructStatVfs(b.getLong(8), b.getLong(72), b.getLong(16), b.getLong(24), b.getLong(32), b.getLong(40), b.getLong(48),
                b.getLong(48), b.getLong(56), b.getLong(80) & ~0x20, b.getLong(64));
    }

    public static StructStatVfs statvfs(String path) throws ErrnoException {
        final ByteBuffer b = struct(120);
        call("statvfs", 43, path, b.array());
        return statvfs(b);
    }

    public static StructStatVfs fstatvfs(FileDescriptor fd) throws ErrnoException {
        final ByteBuffer b = struct(120);
        call("fstatvfs", 44, number(fd), b.array());
        return statvfs(b);
    }

    public static byte[] getxattr(String path, String name) throws ErrnoException {
        final byte[] value = new byte[(int) call("getxattr", 8, path, name, 0L, 0L)];
        return Arrays.copyOf(value, (int) call("getxattr", 8, path, name, value, (long) value.length));
    }

    public static String[] listxattr(String path) throws ErrnoException {
        final byte[] names = new byte[(int) call("listxattr", 11, path, 0L, 0L)];
        if (names.length == 0) return new String[0];
        final int length = (int) call("listxattr", 11, path, names, (long) names.length);
        return new String(names, 0, length, StandardCharsets.UTF_8).split("\\0");
    }

    public static void setxattr(String path, String name, byte[] value, int flags) throws ErrnoException {
        call("setxattr", 5, path, name, value, (long) value.length, (long) flags);
    }

    public static void removexattr(String path, String name) throws ErrnoException {
        call("removexattr", 14, path, name);
    }

    public static int poll(StructPollfd[] fds, int timeoutMs) throws ErrnoException {
        final ByteBuffer b = struct(Math.max(1, fds.length) * 8);
        for (int i = 0; i < fds.length; i++) b.putInt(i * 8, (int) number(fds[i].fd)).putShort(i * 8 + 4, fds[i].events);
        final Object timeout = timeoutMs < 0 ? (Object) 0L : struct(16).putLong(0, timeoutMs / 1000).putLong(8, timeoutMs % 1000 * 1000000L).array();
        final long ready = call("poll", 73, b.array(), (long) fds.length, timeout, 0L, 8L);
        for (int i = 0; i < fds.length; i++) fds[i].revents = b.getShort(i * 8 + 6);
        return (int) ready;
    }

    // --- memory -------------------------------------------------------------------

    public static long mmap(long address, long byteCount, int prot, int flags, FileDescriptor fd, long offset) throws ErrnoException {
        return call("mmap", 222, address, byteCount, (long) prot, (long) flags, number(fd), offset);
    }

    public static void munmap(long address, long byteCount) throws ErrnoException {
        call("munmap", 215, address, byteCount);
    }

    public static void msync(long address, long byteCount, int flags) throws ErrnoException {
        call("msync", 227, address, byteCount, (long) flags);
    }

    public static void mlock(long address, long byteCount) throws ErrnoException {
        call("mlock", 228, address, byteCount);
    }

    public static void munlock(long address, long byteCount) throws ErrnoException {
        call("munlock", 229, address, byteCount);
    }

    public static void mincore(long address, long byteCount, byte[] vector) throws ErrnoException {
        call("mincore", 232, address, byteCount, vector);
    }

    // --- the process --------------------------------------------------------------

    private static int id(int number) {
        return (int) OsHost.call(number);
    }

    public static int getpid() {
        return id(172);
    }

    public static int getppid() {
        return id(173);
    }

    public static int getuid() {
        return id(174);
    }

    public static int geteuid() {
        return id(175);
    }

    public static int getgid() {
        return id(176);
    }

    public static int getegid() {
        return id(177);
    }

    public static int gettid() {
        return id(178);
    }

    // An app may only become itself.
    private static void become(String name, int now, int wanted) throws ErrnoException {
        if (now != wanted) throw new ErrnoException(name, OsConstants.EPERM);
    }

    public static void setuid(int uid) throws ErrnoException {
        become("setuid", getuid(), uid);
    }

    public static void seteuid(int euid) throws ErrnoException {
        become("seteuid", geteuid(), euid);
    }

    public static void setgid(int gid) throws ErrnoException {
        become("setgid", getgid(), gid);
    }

    public static void setegid(int egid) throws ErrnoException {
        become("setegid", getegid(), egid);
    }

    public static int setsid() throws ErrnoException {
        return (int) call("setsid", 157);
    }

    public static int umask(int mask) {
        return (int) OsHost.call(166, (long) mask);
    }

    public static void kill(int pid, int signal) throws ErrnoException {
        call("kill", 129, (long) pid, (long) signal);
    }

    public static int prctl(int option, long arg2, long arg3, long arg4, long arg5) throws ErrnoException {
        return (int) call("prctl", 167, (long) option, arg2, arg3, arg4, arg5);
    }

    public static void execv(String filename, String[] argv) throws ErrnoException {
        throw new ErrnoException("execv", OsConstants.EACCES);
    }

    public static void execve(String filename, String[] argv, String[] envp) throws ErrnoException {
        throw new ErrnoException("execve", OsConstants.EACCES);
    }

    public static StructUtsname uname() {
        final byte[] b = new byte[6 * 65];
        OsHost.call(160, b);
        return new StructUtsname(text(b, 0, 65), text(b, 65, 130), text(b, 130, 195), text(b, 195, 260), text(b, 260, 325));
    }

    public static long sysconf(int name) {
        return OsHost.sysconf(name);
    }

    public static String getenv(String name) {
        return OsHost.getenv(name);
    }

    public static void setenv(String name, String value, boolean overwrite) throws ErrnoException {
        if (value == null) throw new NullPointerException("value == null");
        check("setenv", OsHost.setenv(name, value, overwrite));
    }

    public static void unsetenv(String name) throws ErrnoException {
        check("unsetenv", OsHost.setenv(name, null, true));
    }

    public static String[] environ() {
        return OsHost.environ();
    }

    public static String strerror(int errno) {
        return OsHost.strerror(errno);
    }

    public static String strsignal(int signal) {
        return "Signal " + signal;
    }

    public static String gai_strerror(int error) {
        final String name = OsConstants.gaiName(error);
        return name != null ? name : "Unknown error";
    }

    // --- sockets ------------------------------------------------------------------

    private static ByteBuffer pack(InetAddress address, int port) {
        final byte[] bytes = address.getAddress();
        if (address instanceof Inet6Address) {
            final ByteBuffer b = struct(28).putShort(0, (short) OsConstants.AF_INET6);
            b.order(ByteOrder.BIG_ENDIAN).putShort(2, (short) port).order(ByteOrder.LITTLE_ENDIAN);
            System.arraycopy(bytes, 0, b.array(), 8, 16);
            return b.putInt(24, ((Inet6Address) address).getScopeId());
        }
        final ByteBuffer b = struct(16).putShort(0, (short) OsConstants.AF_INET);
        b.order(ByteOrder.BIG_ENDIAN).putShort(2, (short) port).order(ByteOrder.LITTLE_ENDIAN);
        System.arraycopy(bytes, 0, b.array(), 4, 4);
        return b;
    }

    private static ByteBuffer pack(String name, SocketAddress address) throws ErrnoException {
        if (!(address instanceof InetSocketAddress)) throw new ErrnoException(name, OsConstants.EAFNOSUPPORT);
        final InetSocketAddress inet = (InetSocketAddress) address;
        return pack(inet.getAddress(), inet.getPort());
    }

    private static InetSocketAddress unpack(byte[] address) {
        final int family = (address[0] & 0xff) | (address[1] & 0xff) << 8;
        final int port = (address[2] & 0xff) << 8 | (address[3] & 0xff);
        try {
            if (family == OsConstants.AF_INET) return new InetSocketAddress(InetAddress.getByAddress(Arrays.copyOfRange(address, 4, 8)), port);
            if (family == OsConstants.AF_INET6) return new InetSocketAddress(InetAddress.getByAddress(Arrays.copyOfRange(address, 8, 24)), port);
        } catch (UnknownHostException e) {
            // Not with addresses of these lengths.
        }
        return null;
    }

    // java.net leaves these fields to its own package.
    private static void fill(InetSocketAddress to, byte[] address) {
        final InetSocketAddress from = to != null ? unpack(address) : null;
        if (from == null) return;
        try {
            final java.lang.reflect.Field holder = InetSocketAddress.class.getDeclaredField("holder");
            holder.setAccessible(true);
            final Object fields = holder.get(to);
            for (String name : new String[] {"addr", "port", "hostname"}) {
                final java.lang.reflect.Field field = fields.getClass().getDeclaredField(name);
                field.setAccessible(true);
                field.set(fields, name.equals("addr") ? from.getAddress() : name.equals("port") ? (Object) from.getPort() : null);
            }
        } catch (ReflectiveOperationException | RuntimeException e) {
            android.util.Log.w("Os", "cannot return a socket's address", e);
        }
    }

    public static FileDescriptor socket(int domain, int type, int protocol) throws ErrnoException {
        return descriptor(call("socket", 198, (long) domain, (long) type, (long) protocol));
    }

    public static void socketpair(int domain, int type, int protocol, FileDescriptor fd1, FileDescriptor fd2) throws ErrnoException {
        final ByteBuffer fds = struct(8);
        call("socketpair", 199, (long) domain, (long) type, (long) protocol, fds.array());
        FileDescriptors.set(fd1, fds.getInt(0));
        FileDescriptors.set(fd2, fds.getInt(4));
    }

    public static void bind(FileDescriptor fd, InetAddress address, int port) throws ErrnoException, SocketException {
        final byte[] a = pack(address, port).array();
        call("bind", 200, number(fd), a, (long) a.length);
    }

    public static void bind(FileDescriptor fd, SocketAddress address) throws ErrnoException, SocketException {
        final byte[] a = pack("bind", address).array();
        call("bind", 200, number(fd), a, (long) a.length);
    }

    public static void listen(FileDescriptor fd, int backlog) throws ErrnoException {
        call("listen", 201, number(fd), (long) backlog);
    }

    public static FileDescriptor accept(FileDescriptor fd, InetSocketAddress peerAddress) throws ErrnoException, SocketException {
        final byte[] a = new byte[128];
        final FileDescriptor peer = descriptor(call("accept", 202, number(fd), a, struct(4).putInt(0, a.length).array()));
        fill(peerAddress, a);
        return peer;
    }

    public static void connect(FileDescriptor fd, InetAddress address, int port) throws ErrnoException, SocketException {
        final byte[] a = pack(address, port).array();
        call("connect", 203, number(fd), a, (long) a.length);
    }

    public static void connect(FileDescriptor fd, SocketAddress address) throws ErrnoException, SocketException {
        final byte[] a = pack("connect", address).array();
        call("connect", 203, number(fd), a, (long) a.length);
    }

    public static SocketAddress getsockname(FileDescriptor fd) throws ErrnoException {
        final byte[] a = new byte[128];
        call("getsockname", 204, number(fd), a, struct(4).putInt(0, a.length).array());
        return unpack(a);
    }

    public static SocketAddress getpeername(FileDescriptor fd) throws ErrnoException {
        final byte[] a = new byte[128];
        call("getpeername", 205, number(fd), a, struct(4).putInt(0, a.length).array());
        return unpack(a);
    }

    private static int sendto(FileDescriptor fd, byte[] bytes, int flags, byte[] address) throws ErrnoException {
        if (address == null) return (int) call("sendto", 206, number(fd), bytes, (long) bytes.length, (long) flags, 0L, 0L);
        return (int) call("sendto", 206, number(fd), bytes, (long) bytes.length, (long) flags, address, (long) address.length);
    }

    public static int sendto(FileDescriptor fd, byte[] bytes, int byteOffset, int byteCount, int flags, InetAddress inetAddress, int port)
            throws ErrnoException, SocketException {
        return sendto(fd, Arrays.copyOfRange(bytes, byteOffset, byteOffset + byteCount), flags,
                inetAddress != null ? pack(inetAddress, port).array() : null);
    }

    public static int sendto(FileDescriptor fd, byte[] bytes, int byteOffset, int byteCount, int flags, SocketAddress address)
            throws ErrnoException, SocketException {
        return sendto(fd, Arrays.copyOfRange(bytes, byteOffset, byteOffset + byteCount), flags,
                address != null ? pack("sendto", address).array() : null);
    }

    public static int sendto(FileDescriptor fd, ByteBuffer buffer, int flags, InetAddress inetAddress, int port)
            throws ErrnoException, SocketException {
        final int count = sendto(fd, remaining(buffer), flags, inetAddress != null ? pack(inetAddress, port).array() : null);
        buffer.position(buffer.position() + count);
        return count;
    }

    public static int recvfrom(FileDescriptor fd, byte[] bytes, int byteOffset, int byteCount, int flags, InetSocketAddress srcAddress)
            throws ErrnoException, SocketException {
        java.util.Objects.checkFromIndexSize(byteOffset, byteCount, bytes.length);
        final byte[] part = new byte[byteCount];
        final byte[] a = new byte[128];
        final int count = (int) call("recvfrom", 207, number(fd), part, (long) byteCount, (long) flags, a, struct(4).putInt(0, a.length).array());
        System.arraycopy(part, 0, bytes, byteOffset, Math.min(count, byteCount));
        fill(srcAddress, a);
        return count;
    }

    public static int recvfrom(FileDescriptor fd, ByteBuffer buffer, int flags, InetSocketAddress srcAddress)
            throws ErrnoException, SocketException {
        final byte[] part = new byte[buffer.remaining()];
        final int count = recvfrom(fd, part, 0, part.length, flags, srcAddress);
        buffer.put(part, 0, Math.min(count, part.length));
        return count;
    }

    public static void setsockoptInt(FileDescriptor fd, int level, int option, int value) throws ErrnoException {
        call("setsockopt", 208, number(fd), (long) level, (long) option, struct(4).putInt(0, value).array(), 4L);
    }

    public static void setsockoptTimeval(FileDescriptor fd, int level, int option, StructTimeval value) throws ErrnoException {
        final long millis = value.toMillis();
        call("setsockopt", 208, number(fd), (long) level, (long) option,
                struct(16).putLong(0, millis / 1000).putLong(8, millis % 1000 * 1000).array(), 16L);
    }

    public static StructTimeval getsockoptTimeval(FileDescriptor fd, int level, int option) throws ErrnoException {
        final ByteBuffer value = struct(16);
        call("getsockopt", 209, number(fd), (long) level, (long) option, value.array(), struct(4).putInt(0, 16).array());
        return StructTimeval.fromMillis(value.getLong(0) * 1000 + value.getLong(8) / 1000);
    }

    public static void shutdown(FileDescriptor fd, int how) throws ErrnoException {
        call("shutdown", 210, number(fd), (long) how);
    }

    public static InetAddress inet_pton(int family, String address) {
        // A name would be looked up; an address in digits is only parsed.
        final boolean v6 = address.indexOf(':') >= 0;
        if (v6 != (family == OsConstants.AF_INET6) || !address.matches("[0-9a-fA-F:.]+")) return null;
        if (!v6 && !address.matches("\\d+(\\.\\d+){3}")) return null;
        try {
            return InetAddress.getByName(address);
        } catch (UnknownHostException e) {
            return null;
        }
    }
}
