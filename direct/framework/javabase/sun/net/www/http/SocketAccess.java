package sun.net.www.http;

import java.io.FileDescriptor;
import java.io.IOException;
import java.lang.reflect.AccessibleObject;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.net.Socket;
import java.net.SocketImpl;
import jdk.internal.util.OperatingSystem;
import sun.net.NetworkClient;
import sun.nio.ch.Net;

/** What KeepAliveCache needs to know and set of a connection's socket, and the JDK's classes do not offer. */
final class SocketAccess {
    /** The option for how long sent data may stay unconfirmed until the connection is broken, and a second of it. */
    static final int PATIENCE, SECOND;
    private static final int IDLE, INTERVAL, COUNT;
    private static final int TCP = 6;

    static {
        if (OperatingSystem.isWindows()) {
            PATIENCE = 5;  // TCP_MAXRT
            SECOND = 1;
            IDLE = 3;
            INTERVAL = 17;
            COUNT = 16;
        } else if (OperatingSystem.isMacOS()) {
            PATIENCE = 0x80;  // TCP_RXT_CONNDROPTIME
            SECOND = 1;
            IDLE = 0x10;
            INTERVAL = 0x101;
            COUNT = 0x102;
        } else {
            PATIENCE = 18;  // TCP_USER_TIMEOUT
            SECOND = 1000;
            IDLE = 4;
            INTERVAL = 5;
            COUNT = 6;
        }
    }

    private static Field serverSocket, verifier;
    private static Method impl, descriptor, set, get, poll;
    /** False: everything else here fails. */
    static final boolean READY = !"0".equals(System.getenv("AXRB_DIRECT_HTTP_KEEP_ALIVE")) && find();

    private SocketAccess() {}

    private static boolean find() {
        try {
            serverSocket = open(NetworkClient.class.getDeclaredField("serverSocket"));
            verifier = open(Class.forName("sun.net.www.protocol.https.HttpsClient").getDeclaredField("hv"));
            impl = open(Socket.class.getDeclaredMethod("getImpl"));
            descriptor = open(SocketImpl.class.getDeclaredMethod("getFileDescriptor"));
            set = open(Net.class.getDeclaredMethod("setIntOption0", FileDescriptor.class, boolean.class, int.class, int.class, int.class, boolean.class));
            get = open(Net.class.getDeclaredMethod("getIntOption0", FileDescriptor.class, boolean.class, int.class, int.class));
            poll = open(Net.class.getDeclaredMethod("poll", FileDescriptor.class, int.class, long.class));
            return true;
        } catch (ReflectiveOperationException | RuntimeException e) {
            System.err.println("HTTP: idle connections are closed after 5 seconds, because this JDK is different: " + e);
            return false;
        }
    }

    private static <T extends AccessibleObject> T open(T member) {
        member.setAccessible(true);
        return member;
    }

    private static Object call(Method method, Object on, Object... arguments) throws IOException {
        try {
            return method.invoke(on, arguments);
        } catch (InvocationTargetException e) {
            throw e.getCause() instanceof IOException failed ? failed : new IOException(e.getCause());
        } catch (IllegalAccessException e) {
            throw new IOException(e);
        }
    }

    private static Object read(Field field, Object of) {
        try {
            return field.get(of);
        } catch (IllegalAccessException e) {
            throw new AssertionError(e);  // it was opened
        }
    }

    /** The HostnameVerifier of an https connection's request; else null. */
    static Object verifier(HttpClient client) {
        return READY && verifier.getDeclaringClass().isInstance(client) ? read(verifier, client) : null;
    }

    static Socket socket(HttpClient client) throws IOException {
        if (read(serverSocket, client) instanceof Socket socket) return socket;
        throw new IOException("closed");
    }

    /** Fails for a socket on top of another, as an https proxy or an app's own SSLSocketFactory can make them. */
    private static FileDescriptor descriptor(Socket socket) throws IOException {
        if (call(descriptor, call(impl, socket)) instanceof FileDescriptor fd && fd.valid()) return fd;
        throw new IOException("not the connection's own socket");
    }

    static void set(Socket socket, int option, int value) throws IOException {
        call(set, null, descriptor(socket), false, TCP, option, value, false);
    }

    static int get(Socket socket, int option) throws IOException {
        return (int) call(get, null, descriptor(socket), false, TCP, option);
    }

    /** Whether a read would return at once: with data, the end or an error. */
    static boolean readable(Socket socket) throws IOException {
        return (int) call(poll, null, descriptor(socket), (int) Net.POLLIN, 0L) != 0;
    }

    /** Asks the other side every 10 s if it is there. After 5 questions, a second apart, without an answer the connection is closed. */
    static boolean probe(HttpClient client) {
        try {
            final Socket socket = socket(client);
            set(socket, IDLE, 10);
            set(socket, INTERVAL, 1);
            set(socket, COUNT, 5);
            socket.setKeepAlive(true);
            return true;
        } catch (IOException e) {
            return false;
        }
    }
}
