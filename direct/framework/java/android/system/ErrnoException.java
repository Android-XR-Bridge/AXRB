package android.system;

import java.io.IOException;
import java.net.SocketException;

/** A system call failed: which one, and errno. */
public final class ErrnoException extends Exception {
    private final String functionName;
    public final int errno;

    public ErrnoException(String functionName, int errno) {
        this(functionName, errno, null);
    }

    public ErrnoException(String functionName, int errno, Throwable cause) {
        super(cause);
        this.functionName = functionName;
        this.errno = errno;
    }

    @Override
    public String getMessage() {
        String name = OsConstants.errnoName(errno);
        if (name == null) name = "errno " + errno;
        return functionName + " failed: " + name + " (" + Os.strerror(errno) + ")";
    }

    public IOException rethrowAsIOException() throws IOException {
        throw new IOException(getMessage(), this);
    }

    public SocketException rethrowAsSocketException() throws SocketException {
        final SocketException e = new SocketException(getMessage());
        e.initCause(this);
        throw e;
    }
}
