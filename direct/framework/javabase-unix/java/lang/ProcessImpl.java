package java.lang;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Map;

/**
 * Programs an app starts (Runtime.exec, ProcessBuilder). Android's are not
 * here, and the host has others under the same names: an app's "rm" or "su"
 * must not run on the user's own files. So there are none, as on a device that
 * lacks the program.
 */
final class ProcessImpl extends Process {
    private ProcessImpl() {}

    static Process start(String[] command, Map<String, String> environment, String directory, ProcessBuilder.Redirect[] redirects,
            boolean redirectErrorStream) throws IOException {
        throw new IOException("error=2, No such file or directory");
    }

    @Override
    public OutputStream getOutputStream() {
        return null;
    }

    @Override
    public InputStream getInputStream() {
        return null;
    }

    @Override
    public InputStream getErrorStream() {
        return null;
    }

    @Override
    public int waitFor() {
        return -1;
    }

    @Override
    public int exitValue() {
        return -1;
    }

    @Override
    public void destroy() {}
}
